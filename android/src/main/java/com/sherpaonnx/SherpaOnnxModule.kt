package com.sherpaonnx

import android.content.Context
import android.content.pm.ApplicationInfo
import android.media.AudioDeviceInfo
import android.media.AudioManager
import android.net.Uri
import android.os.Build
import android.os.Handler
import android.os.Looper
import android.provider.OpenableColumns
import android.util.Base64
import android.util.Log
import com.facebook.react.bridge.ReadableArray
import com.facebook.react.bridge.ReactApplicationContext
import com.facebook.react.bridge.Promise
import com.facebook.react.bridge.ReadableMap
import com.facebook.react.bridge.Arguments
import com.facebook.react.module.annotations.ReactModule
import com.facebook.react.modules.core.DeviceEventManagerModule
import com.sherpaonnx.errors.InitRejectionPromise
import com.sherpaonnx.pcm.PcmPlayerService
import com.sherpaonnx.audio.pipeline.OfflineEntry
import com.sherpaonnx.audio.pipeline.PipelineAudioRegistry
import com.sherpaonnx.audio.pipeline.PipelineNotFoundException
import com.sherpaonnx.audio.pipeline.PipelineNotRunningException
import com.sherpaonnx.audio.pipeline.StreamingPipelineRegistry
import com.sherpaonnx.alignment.facade.SherpaOnnxAlignmentHelper
import com.sherpaonnx.archive.core.SherpaOnnxExtractionNotificationHelper
import com.sherpaonnx.archive.facade.SherpaOnnxArchiveHelper
import com.sherpaonnx.assets.facade.SherpaOnnxAssetHelper
import com.sherpaonnx.download.ForegroundDownloader
import com.sherpaonnx.audiotagging.facade.SherpaOnnxAudioTaggingHelper
import com.sherpaonnx.audiotagging.facade.SherpaOnnxAudioTaggingLivePipelineHelper
import com.sherpaonnx.enhancement.facade.SherpaOnnxEnhancementHelper
import com.sherpaonnx.separation.facade.SherpaOnnxSeparationHelper
import com.sherpaonnx.speakerembedding.facade.SherpaOnnxSpeakerEmbeddingHelper
import com.sherpaonnx.speakeridentification.facade.SherpaOnnxSpeakerIdentificationLivePipelineHelper
import com.sherpaonnx.diarization.facade.SherpaOnnxDiarizationHelper
import com.sherpaonnx.punctuation.facade.SherpaOnnxOfflinePunctuationLivePipelineHelper
import com.sherpaonnx.punctuation.facade.SherpaOnnxOnlinePunctuationHelper
import com.sherpaonnx.punctuation.facade.SherpaOnnxPunctuationHelper
import com.sherpaonnx.kws.facade.SherpaOnnxKwsHelper
import com.sherpaonnx.slid.facade.SherpaOnnxLanguageIdHelper
import com.sherpaonnx.slid.facade.SherpaOnnxLanguageIdLivePipelineHelper
import com.sherpaonnx.fileio.FileIOErrorCodes
import com.sherpaonnx.fileio.FileIOException
import com.sherpaonnx.stt.core.SttErrorCodes
import com.sherpaonnx.stt.facade.SherpaOnnxOfflineSttLivePipelineHelper
import com.sherpaonnx.stt.facade.SherpaOnnxOnlineSttHelper
import com.sherpaonnx.stt.facade.SherpaOnnxSttHelper
import com.sherpaonnx.tts.core.SherpaOnnxTtsCoordinator
import com.sherpaonnx.tts.facade.SherpaOnnxCommonTtsHelper
import com.sherpaonnx.tts.facade.SherpaOnnxOfflineTtsHelper
import com.sherpaonnx.vad.facade.SherpaOnnxVadHelper
import java.io.File
import java.util.Locale
import java.util.concurrent.ConcurrentHashMap
import org.json.JSONObject

@ReactModule(name = SherpaOnnxModule.NAME)
class SherpaOnnxModule(reactContext: ReactApplicationContext) :
  NativeSherpaOnnxSpec(reactContext) {

  private val mainHandler = Handler(Looper.getMainLooper())

  private val memoryPressureMonitor =
    com.sherpaonnx.memory.MemoryPressureMonitor(reactContext)

  init {
    SherpaOnnxNativeLoader.ensureLoaded()
    instance = this
    memoryPressureMonitor.install()
    com.sherpaonnx.segment.pipeline.SegmentBufferEventBridge.emitSegmentAppended = { segmentBufferId, rec, segIdx, totalSeg ->
      try {
        val eventEmitter = reactApplicationContext
          .getJSModule(com.facebook.react.modules.core.DeviceEventManagerModule.RCTDeviceEventEmitter::class.java)
        val annotation = com.sherpaonnx.segment.engine.SegmentationEngineRegistry
          .peekSegmentAnnotation(rec.id)
        val m = com.facebook.react.bridge.Arguments.createMap()
        m.putString("segmentBufferId", segmentBufferId)
        m.putString("segmentId", rec.id)
        m.putString("kind", rec.kind)
        m.putInt("segmentIndex", segIdx)
        m.putInt("totalSegments", totalSeg)
        m.putString("sourceAudioBufferId", rec.sourceAudioBufferId)
        m.putInt("startSample", rec.startSample)
        m.putInt("endSample", rec.endSample)
        m.putInt("sampleRate", rec.sampleRate)
        m.putDouble("durationUs", rec.durationUs.toDouble())
        if (annotation != null) {
          m.putString("reason", annotation.reason)
          m.putString("source", annotation.source)
          m.putDouble("createdAtMs", annotation.createdAtMs.toDouble())
        } else {
          m.putString("reason", "manual_commit")
          m.putString("source", "manual")
          m.putDouble("createdAtMs", System.currentTimeMillis().toDouble())
        }
        rec.confidence?.let { m.putDouble("confidence", it) }
        // Notify-only: pull payload via getLiveSegmentBufferSegments / readLiveSegment.
        eventEmitter.emit("pipelineLiveSegmentAppended", m)
      } catch (_: Exception) {
      }
    }
    com.sherpaonnx.text.pipeline.TextPipelineRegistry.liveTextPartialEmitter = { entry, source ->
      maybeEmitLiveTextPartial(entry, source)
    }
    tryInstallJsiBindings()
    installForegroundDownloadEvents()
  }

  private fun installForegroundDownloadEvents() {
    ForegroundDownloader.eventListener =
      object : ForegroundDownloader.EventListener {
        override fun onBegin(
          id: String,
          expectedBytes: Long,
          headers: Map<String, String>,
        ) {
          emitForegroundDownloadEvent("sherpaForegroundDownloadBegin") { map ->
            map.putString("id", id)
            map.putDouble("expectedBytes", expectedBytes.toDouble())
            val headersMap = Arguments.createMap()
            for ((k, v) in headers) {
              headersMap.putString(k, v)
            }
            map.putMap("headers", headersMap)
          }
        }

        override fun onProgress(id: String, bytesDownloaded: Long, bytesTotal: Long) {
          emitForegroundDownloadEvent("sherpaForegroundDownloadProgress") { map ->
            map.putString("id", id)
            map.putDouble("bytesDownloaded", bytesDownloaded.toDouble())
            map.putDouble("bytesTotal", bytesTotal.toDouble())
          }
        }

        override fun onComplete(
          id: String,
          location: String,
          bytesDownloaded: Long,
          bytesTotal: Long,
        ) {
          emitForegroundDownloadEvent("sherpaForegroundDownloadComplete") { map ->
            map.putString("id", id)
            map.putString("location", location)
            map.putDouble("bytesDownloaded", bytesDownloaded.toDouble())
            map.putDouble("bytesTotal", bytesTotal.toDouble())
          }
        }

        override fun onError(id: String, error: String, errorCode: Int) {
          emitForegroundDownloadEvent("sherpaForegroundDownloadError") { map ->
            map.putString("id", id)
            map.putString("error", error)
            map.putInt("errorCode", errorCode)
          }
        }
      }
  }

  private fun emitForegroundDownloadEvent(
    eventName: String,
    block: (com.facebook.react.bridge.WritableMap) -> Unit,
  ) {
    try {
      val eventEmitter =
        reactApplicationContext.getJSModule(
          DeviceEventManagerModule.RCTDeviceEventEmitter::class.java
        )
      val payload = Arguments.createMap()
      block(payload)
      eventEmitter.emit(eventName, payload)
    } catch (_: Exception) {
    }
  }

  private val assetHelper = SherpaOnnxAssetHelper(reactApplicationContext, NAME)
  private val sttHelper = SherpaOnnxSttHelper(
    reactApplicationContext,
    { modelDir, assetName, modelType, quantization, debug ->
      Companion.nativeDetectSttModel(modelDir, assetName, modelType, quantization, debug)
    },
    NAME
  )
  private val onlineSttHelper = SherpaOnnxOnlineSttHelper(reactApplicationContext, NAME)
  private val kwsHelper = SherpaOnnxKwsHelper(reactApplicationContext)
  private val offlineSttLivePipelineHelper = SherpaOnnxOfflineSttLivePipelineHelper(
    reactApplicationContext,
    sttHelper,
    NAME,
  )
  private val pcmPlayerService = PcmPlayerService(reactApplicationContext).also {
    it.onPlayerEnded = { playerId, bufferId ->
      try {
        val eventEmitter = reactApplicationContext
          .getJSModule(DeviceEventManagerModule.RCTDeviceEventEmitter::class.java)
        val payload = Arguments.createMap()
        payload.putString("playerId", playerId)
        payload.putString("bufferId", bufferId)
        eventEmitter.emit("pcmPlayerEnded", payload)
      } catch (_: Exception) {
        // JS context may be torn down
      }
    }
    it.onPlayerPosition = { playerId, bufferId, positionUs ->
      try {
        val eventEmitter = reactApplicationContext
          .getJSModule(DeviceEventManagerModule.RCTDeviceEventEmitter::class.java)
        val payload = Arguments.createMap()
        payload.putString("playerId", playerId)
        payload.putString("bufferId", bufferId)
        payload.putDouble("positionUs", positionUs)
        eventEmitter.emit("pcmPlayerPosition", payload)
      } catch (_: Exception) {
        // JS context may be torn down
      }
    }
  }
  private val ttsHelper = SherpaOnnxTtsCoordinator(
    reactApplicationContext,
    { modelDir, assetName, modelType, quantization -> Companion.nativeDetectTtsModel(modelDir, assetName, modelType, quantization) },
  )
  private val offlineTtsHelper = SherpaOnnxOfflineTtsHelper(ttsHelper)
  private val commonTtsHelper = SherpaOnnxCommonTtsHelper(ttsHelper)
  private val fileIOHelper = com.sherpaonnx.fileio.FileIOHelper(reactApplicationContext)
  private val videoNofdPins =
    ConcurrentHashMap<String, com.sherpaonnx.fileio.DemuxableOpenedSource>()
  private val alignmentHelper = SherpaOnnxAlignmentHelper()
  private val enhancementHelper = SherpaOnnxEnhancementHelper(
    reactApplicationContext,
    { modelDir, assetName, modelType, quantization -> Companion.nativeDetectEnhancementModel(modelDir, assetName, modelType, quantization) }
  )
  private val separationHelper = SherpaOnnxSeparationHelper(
    reactApplicationContext,
    { modelDir, assetName, modelType, quantization -> Companion.nativeDetectSeparationModel(modelDir, assetName, modelType, quantization) }
  )
  private val speakerEmbeddingHelper = SherpaOnnxSpeakerEmbeddingHelper(
    { modelDir, assetName, modelType, quantization ->
      Companion.nativeDetectSpeakerEmbeddingModel(modelDir, assetName, modelType, quantization)
    }
  )
  private val speakerIdentificationLivePipelineHelper =
    SherpaOnnxSpeakerIdentificationLivePipelineHelper(
      reactApplicationContext,
      speakerEmbeddingHelper,
      NAME,
    )
  private val diarizationHelper = SherpaOnnxDiarizationHelper(
    reactApplicationContext,
    { modelDir, assetName, modelType, quantization ->
      Companion.nativeDetectDiarizationModel(modelDir, assetName, modelType, quantization)
    }
  )
  private val languageIdHelper = SherpaOnnxLanguageIdHelper()
  private val languageIdLivePipelineHelper =
    SherpaOnnxLanguageIdLivePipelineHelper(
      reactApplicationContext,
      languageIdHelper,
      NAME,
    )
  private val audioTaggingHelper = SherpaOnnxAudioTaggingHelper(
    { modelDir, assetName, modelType, quantization ->
      Companion.nativeDetectAudioTaggingModel(modelDir, assetName, modelType, quantization)
    }
  )
  private val audioTaggingLivePipelineHelper =
    SherpaOnnxAudioTaggingLivePipelineHelper(
      reactApplicationContext,
      audioTaggingHelper,
      NAME,
    )
  private val archiveHelper = SherpaOnnxArchiveHelper()
  private val vadHelper = SherpaOnnxVadHelper(
    reactApplicationContext,
    { modelDir, assetName, modelType, quantization ->
      Companion.nativeDetectVadModel(modelDir, assetName, modelType, quantization)
    }
  )
  private val punctuationHelper = SherpaOnnxPunctuationHelper(
    { modelDir, assetName, modelType, quantization ->
      Companion.nativeDetectPunctuationModel(modelDir, assetName, modelType, quantization)
    }
  )
  private val ocrHelper = com.sherpaonnx.ocr.facade.SherpaOnnxOcrHelper(
    emitProgress = { operationId, done, total, phase, frameIndex, frameCount ->
      emitOcrProgress(operationId, done, total, phase, frameIndex, frameCount)
    }
  )
  private val pdfHelper = com.sherpaonnx.pdf.facade.SherpaOnnxPdfHelper(reactApplicationContext)
  private val documentHelper =
    com.sherpaonnx.document.facade.SherpaOnnxDocumentHelper(reactApplicationContext)
  private val readerHelper =
    com.sherpaonnx.reader.facade.SherpaOnnxReaderHelper(reactApplicationContext)
  private val onlinePunctuationHelper = SherpaOnnxOnlinePunctuationHelper(
    reactApplicationContext,
    { modelDir, assetName, modelType, quantization ->
      Companion.nativeDetectPunctuationModel(modelDir, assetName, modelType, quantization)
    }
  )
  private val offlinePunctuationLivePipelineHelper =
    SherpaOnnxOfflinePunctuationLivePipelineHelper(
      reactApplicationContext,
      punctuationHelper,
      NAME,
    )
  private var inputDevicesListenerRemove: (() -> Unit)? = null
  @Volatile private var micToLiveSink: com.sherpaonnx.audio.pipeline.MicToLiveBufferSink? = null
  private fun maybeEmitLiveTextPartial(
    entry: com.sherpaonnx.text.pipeline.LiveTextEntry,
    source: String,
  ) {
    com.sherpaonnx.textbuffer.LiveTextPartialEmitPolicy.maybeEmit(
      reactApplicationContext,
      entry,
      source,
    )
  }

  private fun emitLiveTextSegment(
    liveBufferId: String,
    segment: com.sherpaonnx.text.pipeline.TextSegment,
    totalSegments: Int,
  ) {
    // Notify-only: pull text/meta via getLiveTextBufferSegments.
    val snapshotSource = segment.source
    val snapshotIndex = segment.segmentIndex
    val utf16Length = segment.text.length

    val emit = Runnable {
      try {
        val eventEmitter = reactApplicationContext
          .getJSModule(DeviceEventManagerModule.RCTDeviceEventEmitter::class.java)
        val payload = Arguments.createMap().apply {
          putString("liveBufferId", liveBufferId)
          putInt("totalSegments", totalSegments)
          putString("source", snapshotSource)
          putInt("segmentIndex", snapshotIndex)
          putInt("utf16Length", utf16Length)
        }
        eventEmitter.emit("pipelineLiveTextSegmentAppended", payload)
      } catch (e: Exception) {
        android.util.Log.w(
          "SherpaOnnxText",
          "[SherpaOnnx:text] emitLiveTextSegment failed: ${e.message}",
        )
      }
    }
    if (Looper.myLooper() == Looper.getMainLooper()) {
      emit.run()
    } else {
      mainHandler.post(emit)
    }
  }

  private fun normalizeInputDeviceKind(type: Int): String =
    com.sherpaonnx.audio.session.AudioInputKinds.kindOf(type)

  private external fun nativeInstallJSI(jsiRuntimePointer: Long): Boolean

  private fun tryInstallJsiBindings(): Boolean {
    return try {
      val jsContextHolder = reactApplicationContext.javaScriptContextHolder ?: return false
      val jsContext = jsContextHolder.get()
      if (jsContext == 0L) {
        false
      } else {
        // JSI binds directly to shared C++ AudioRegistry (no Kotlin registry hop).
        nativeInstallJSI(jsContext)
      }
    } catch (_: Exception) {
      false
    }
  }

  override fun initialize() {
    super.initialize()
    tryInstallJsiBindings()
    com.sherpaonnx.audio.session.PaAudioSessionCoordinator.initialize(reactApplicationContext)
    inputDevicesListenerRemove?.invoke()
    inputDevicesListenerRemove = com.sherpaonnx.audio.session.PaAudioSessionCoordinator.addInputDevicesListener {
      emitDeviceEvent("pipelineAudioInputsChanged", Arguments.createMap())
    }
    PipelineAudioRegistry.initializeWithCacheDir(
      reactApplicationContext,
      reactApplicationContext.cacheDir
    )
    com.sherpaonnx.text.pipeline.TextPipelineRegistry.initializeWithCacheDir(
      reactApplicationContext.cacheDir
    )
    com.sherpaonnx.segment.pipeline.SegmentPipelineRegistry.initializeWithCacheDir(
      reactApplicationContext.cacheDir
    )
  }

  private fun emitDeviceEvent(name: String, payload: com.facebook.react.bridge.WritableMap) {
    try {
      reactApplicationContext
        .getJSModule(DeviceEventManagerModule.RCTDeviceEventEmitter::class.java)
        .emit(name, payload)
    } catch (_: Exception) {
      // The React context may already be gone.
    }
  }

  private fun emitPipelineLiveAudioChunk(event: com.sherpaonnx.audio.pipeline.LiveFramesAppendedEvent) {
    val eventEmitter = reactApplicationContext
      .getJSModule(DeviceEventManagerModule.RCTDeviceEventEmitter::class.java)
    val payload = Arguments.createMap()
    payload.putString("liveBufferId", event.liveBufferId)
    payload.putString("appendKind", event.appendKind.wireValue)
    event.ingressSource?.let { payload.putString("ingressSource", it.wireValue) }
    event.pipelineWriter?.let { payload.putString("pipelineWriter", it.wireValue) }
    payload.putInt("sampleRate", event.sampleRate)
    payload.putInt("frameCount", event.frameCount)
    payload.putDouble("totalSamplesWritten", event.totalSamplesWritten.toDouble())
    eventEmitter.emit("pipelineLiveAudioChunk", payload)
  }

  override fun installJsi(): Boolean {
    return tryInstallJsiBindings()
  }

  override fun getName(): String {
    return NAME
  }

  override fun invalidate() {
    super.invalidate()
    // A JS reload ends every running decode / ingest: an ingest blocked behind a reader that
    // stopped would otherwise keep its decode thread (and the buffer) for good.
    decodeCancelFlags.values.forEach { it.set(true) }
    memoryPressureMonitor.uninstall()
    inputDevicesListenerRemove?.invoke()
    inputDevicesListenerRemove = null
    micToLiveSink?.stop()
    micToLiveSink = null
    com.sherpaonnx.text.pipeline.TextPipelineRegistry.liveTextPartialEmitter = null
    com.sherpaonnx.textbuffer.LiveTextPartialEmitPolicy.clearThrottleState()
    modelLifecycleRunner.shutdown()
    detectExecutor.shutdown()
    onlineSttHelper.shutdown()
    kwsHelper.shutdown()
    commonTtsHelper.shutdown()
    alignmentHelper.shutdown()
    enhancementHelper.shutdown()
    speakerEmbeddingHelper.shutdown()
    diarizationHelper.shutdown()
    languageIdHelper.shutdown()
    audioTaggingHelper.shutdown()
    punctuationHelper.shutdown()
    onlinePunctuationHelper.shutdown()
    ocrHelper.shutdown()
    pdfHelper.shutdown()
    documentHelper.shutdown()
    readerHelper.shutdown()
    vadHelper.shutdown()
    pcmPlayerService.shutdown()
    com.sherpaonnx.audio.session.PaAudioSessionCoordinator.resetAll()
    com.sherpaonnx.segment.engine.SegmentationEngineRegistry.releaseAll()
    com.sherpaonnx.text.pipeline.TextPipelineRegistry.releaseAll()
    com.sherpaonnx.segment.pipeline.SegmentPipelineRegistry.releaseAll()
    com.sherpaonnx.segment.core.SegmentLinkMapRegistry.releaseAll()
  }

  /**
   * Test method to verify sherpa-onnx native library is loaded.
   * This is a minimal "Hello World" test for Phase 1.
   */
  override fun testSherpaInit(promise: Promise) {
    try {
      val result = nativeTestSherpaInit()
      promise.resolve(result)
    } catch (e: Exception) {
      android.util.Log.e(NAME, "TEST_INIT_FAILED: Failed to test sherpa-onnx initialization", e)
      promise.reject("TEST_INIT_FAILED", "Failed to test sherpa-onnx initialization", e)
    }
  }

  override fun getNativeDiagnosticSnapshot(promise: Promise) {
    try {
      val json = nativeGetDiagnosticSnapshot()
      promise.resolve(json)
    } catch (e: Exception) {
      promise.reject("DIAGNOSTICS_SNAPSHOT_FAILED", e.message, e)
    }
  }

  override fun setDebugOomInjection(spec: String?, promise: Promise) {
    try {
      promise.resolve(nativeSetDebugOomInjection(spec))
    } catch (e: Exception) {
      promise.reject("DIAGNOSTICS_OOM_INJECTION_FAILED", e.message, e)
    }
  }

  override fun getDebugOomInjection(promise: Promise) {
    try {
      promise.resolve(nativeGetDebugOomInjection())
    } catch (e: Exception) {
      promise.reject("DIAGNOSTICS_OOM_INJECTION_FAILED", e.message, e)
    }
  }

  override fun configureNativeDiagnostics(config: ReadableMap?, promise: Promise) {
    try {
      val enabled = if (config != null && config.hasKey("enabled") && !config.isNull("enabled")) {
        config.getBoolean("enabled")
      } else {
        true
      }
      val installSignalHandler =
        if (config != null && config.hasKey("installSignalHandler") && !config.isNull("installSignalHandler")) {
          config.getBoolean("installSignalHandler")
        } else {
          true
        }
      nativeInitDiagnostics(enabled, installSignalHandler)
      promise.resolve(null)
    } catch (e: Exception) {
      promise.reject("DIAGNOSTICS_CONFIGURE_FAILED", e.message, e)
    }
  }

  /** Asset path for embedded QNN test model (ORT testdata: qnn_multi_ctx_embed). */
  private val qnnTestModelAsset = "testModels/qnn_multi_ctx_embed.onnx"

  // ── Pipeline Audio Session Coordinator ──────────────────────────────────────

  override fun configurePipelineAudioSession(config: ReadableMap?, promise: Promise) {
    try {
      val keepActiveWhenIdle = config?.takeIf { it.hasKey("keepActiveWhenIdle") && !it.isNull("keepActiveWhenIdle") }
        ?.getBoolean("keepActiveWhenIdle") ?: false
      com.sherpaonnx.audio.session.PaAudioSessionCoordinator.configurePolicy(keepActiveWhenIdle)
      promise.resolve(null)
    } catch (e: Exception) {
      promise.reject("AUDIO_SESSION_CONFIG_FAILED", e.message, e)
    }
  }

  override fun setPipelineAudioRoutePreference(inputDeviceId: String?, outputDeviceId: String?, promise: Promise) {
    try {
      val inputId = inputDeviceId?.trim()?.takeIf { it.isNotEmpty() }?.toIntOrNull()
      val outputId = outputDeviceId?.trim()?.takeIf { it.isNotEmpty() }?.toIntOrNull()
      com.sherpaonnx.audio.session.PaAudioSessionCoordinator.setRoutePreference(inputId, outputId)
      promise.resolve(null)
    } catch (e: Exception) {
      promise.reject("AUDIO_SESSION_ROUTE_FAILED", e.message, e)
    }
  }

  override fun clearPipelineAudioRoutePreference(promise: Promise) {
    try {
      com.sherpaonnx.audio.session.PaAudioSessionCoordinator.clearRoutePreference()
      promise.resolve(null)
    } catch (e: Exception) {
      promise.reject("AUDIO_SESSION_ROUTE_FAILED", e.message, e)
    }
  }

  override fun getPipelineAudioSessionState(promise: Promise) {
    try {
      val snapshot = com.sherpaonnx.audio.session.PaAudioSessionCoordinator.stateSnapshot()
      val map = Arguments.createMap()
      map.putBoolean("active", snapshot["active"] as? Boolean ?: false)
      map.putString("profile", snapshot["profile"] as? String ?: "inactive")
      map.putInt("activeMicOwners", snapshot["activeMicOwners"] as? Int ?: 0)
      map.putInt("activePcmOwners", snapshot["activePcmOwners"] as? Int ?: 0)
      val prefInput = snapshot["preferredInputDeviceId"] as? String
      if (prefInput != null) map.putString("preferredInputDeviceId", prefInput) else map.putNull("preferredInputDeviceId")
      val prefOutput = snapshot["preferredOutputDeviceId"] as? String
      if (prefOutput != null) map.putString("preferredOutputDeviceId", prefOutput) else map.putNull("preferredOutputDeviceId")
      val curInput = snapshot["currentInputDeviceId"] as? String
      if (curInput != null) map.putString("currentInputDeviceId", curInput) else map.putNull("currentInputDeviceId")
      val curOutput = snapshot["currentOutputDeviceId"] as? String
      if (curOutput != null) map.putString("currentOutputDeviceId", curOutput) else map.putNull("currentOutputDeviceId")
      promise.resolve(map)
    } catch (e: Exception) {
      promise.reject("AUDIO_SESSION_STATE_FAILED", e.message, e)
    }
  }

  /**
   * The shared native provider probe (ort/ProviderProbe.h) for `name`: providerCompiled,
   * hasAccelerator and canInit (a session builds, the provider took a node, the output matches cpu),
   * plus `reason` / `message` when canInit is false. `modelBase64` is the model whose session is
   * probed; without it the native built-in model is used (QNN: the QNN test model from the assets,
   * which is a context binary). `provider` is `<name>` or `<name>:<file>`, the entries engines take.
   */
  private fun probeProvider(
    promise: Promise,
    label: String,
    name: String,
    modelBase64: String?,
    provider: String?,
    modelAsset: String? = null,
  ) {
    val code = "PROVIDER_${label}_PROBE_FAILED"
    val entry = try {
      com.sherpaonnx.provider.ProviderProbe.entryFor(name, provider)
    } catch (e: com.sherpaonnx.provider.ProviderProbe.InvalidEntryException) {
      promise.reject("PROVIDER_INVALID_REQUEST", e.message, e)
      return
    }
    runDetect(promise, code) {
      try {
        // Decoded here, on the detect pool, not on the module thread (a large model is large).
        val bytes: ByteArray? = if (!modelBase64.isNullOrEmpty()) {
          val decoded = try {
            android.util.Base64.decode(modelBase64, android.util.Base64.DEFAULT)
          } catch (e: IllegalArgumentException) {
            promise.reject(code, "modelBase64 is not valid base64", e)
            return@runDetect
          }
          if (decoded.isEmpty()) {
            promise.reject(code, "modelBase64 is not valid base64")
            return@runDetect
          }
          decoded
        } else {
          modelAsset?.let { loadTestModelFromAssets(it) }
        }
        val result = com.sherpaonnx.provider.ProviderProbe.parse(
          nativeProbeProvider(entry, bytes, android.os.Build.VERSION.SDK_INT)
        )
        val map = Arguments.createMap()
        map.putBoolean("providerCompiled", result.providerCompiled)
        map.putBoolean("hasAccelerator", result.hasAccelerator)
        map.putBoolean("canInit", result.canInit)
        result.reason?.let { map.putString("reason", it) }
        result.message?.let { map.putString("message", it) }
        android.util.Log.i(
          NAME,
          "$label support: providerCompiled=${result.providerCompiled} hasAccelerator=${result.hasAccelerator} " +
            "canInit=${result.canInit} reason=${result.reason ?: "-"}"
        )
        promise.resolve(map)
      } catch (e: Exception) {
        android.util.Log.e(NAME, "get${label}Support failed", e)
        promise.reject(code, "Failed to get $label support: ${e.message}", e)
      }
    }
  }

  /** QNN support. Without `modelBase64` the probe session is the QNN test model (ORT testdata: qnn_multi_ctx_embed). */
  override fun getQnnSupport(modelBase64: String?, provider: String?, promise: Promise) {
    probeProvider(promise, "QNN", "qnn", modelBase64, provider, qnnTestModelAsset)
  }

  // ─── FileSource helpers ──────────────────────────────────────────────

  override fun resolveAppBaseDir(base: String, promise: Promise) {
    try {
      val dir = when (base) {
        "cache" -> reactApplicationContext.cacheDir
        "documents" -> java.io.File(reactApplicationContext.filesDir, "docs")
        "files" -> reactApplicationContext.filesDir
        "tmp" -> java.io.File(reactApplicationContext.cacheDir, "tmp")
        "externalFiles" -> reactApplicationContext.getExternalFilesDir(null)
          ?: throw FileIOException(
            FileIOErrorCodes.UNSUPPORTED_ON_PLATFORM,
            "No external files directory available"
          )
        "apkAsset" -> throw FileIOException(
          FileIOErrorCodes.UNSUPPORTED_LOCATION_KIND,
          "AppBaseDir 'apkAsset' does not map to a sandbox directory. Use FileSource app:apkAsset or resolveBundledAssetPath for APK assets."
        )
        "appBundle" -> throw FileIOException(
          FileIOErrorCodes.UNSUPPORTED_ON_PLATFORM,
          "AppBaseDir 'appBundle' is iOS-only"
        )
        else -> throw FileIOException(
          FileIOErrorCodes.UNSUPPORTED_LOCATION_KIND,
          "Unknown AppBaseDir: $base"
        )
      }

      if (!dir.exists() && !dir.mkdirs() && !dir.exists()) {
        throw FileIOException(
          FileIOErrorCodes.WRITE_FAILED,
          "Failed to create app base directory: ${dir.absolutePath}"
        )
      }

      promise.resolve(dir.absolutePath)
    } catch (e: FileIOException) {
      promise.reject(e.code, e.message, e)
    } catch (e: Exception) {
      promise.reject(
        FileIOErrorCodes.RESOLVE_FAILED,
        "Failed to resolve app base directory: ${e.message}",
        e
      )
    }
  }

  override fun getAvailableProviders(promise: Promise) {
    try {
      val list = Arguments.createArray()
      for (p in nativeAvailableProviders()) {
        list.pushString(p)
      }
      promise.resolve(list)
    } catch (e: Exception) {
      android.util.Log.e(NAME, "getAvailableProviders failed", e)
      promise.reject("PROVIDER_LIST_FAILED", "Failed to get available providers: ${e.message}", e)
    }
  }

  /** True in a debuggable app (a debug build): the only place the QNN test simulation works. */
  private fun isDebuggableApp(): Boolean =
    (reactApplicationContext.applicationInfo.flags and android.content.pm.ApplicationInfo.FLAG_DEBUGGABLE) != 0

  @Volatile
  private var qnnSimulation: com.sherpaonnx.provider.QnnDevice.Simulation? = null

  /** The device's QNN facts (SoC manufacturer and model); the judgement is made in JS. */
  override fun getQnnDeviceFacts(promise: Promise) {
    try {
      val facts = com.sherpaonnx.provider.QnnDevice.read(
        android.os.Build.VERSION.SDK_INT,
        if (android.os.Build.VERSION.SDK_INT >= 31) android.os.Build.SOC_MANUFACTURER else null,
        if (android.os.Build.VERSION.SDK_INT >= 31) android.os.Build.SOC_MODEL else null,
        qnnSimulation,
      )
      val map = Arguments.createMap()
      map.putString("platform", "android")
      map.putInt("androidApi", facts.androidApi)
      if (facts.socManufacturer != null) map.putString("socManufacturer", facts.socManufacturer) else map.putNull("socManufacturer")
      if (facts.socModel != null) map.putString("socModel", facts.socModel) else map.putNull("socModel")
      map.putBoolean("simulated", facts.simulated)
      promise.resolve(map)
    } catch (e: Exception) {
      android.util.Log.e(NAME, "getQnnDeviceFacts failed", e)
      promise.reject("PROVIDER_QNN_DEVICE_INFO_FAILED", "Failed to read the QNN device facts: ${e.message}", e)
    }
  }

  /** Debug-only QNN simulation (see QnnDevice.Simulation); `null` clears. Resolves whether it is available. */
  override fun setDebugQnnSimulation(spec: String?, promise: Promise) {
    try {
      if (!isDebuggableApp()) {
        qnnSimulation = null
        promise.resolve(false)
        return
      }
      val sim = com.sherpaonnx.provider.QnnDevice.Simulation.parse(spec)
      qnnSimulation = sim
      // The runtime part lives in native code (compiled out of release builds).
      promise.resolve(nativeSetQnnRuntimeSimulation(sim?.runtime ?: ""))
    } catch (e: IllegalArgumentException) {
      promise.reject("PROVIDER_INVALID_REQUEST", e.message, e)
    } catch (e: Exception) {
      promise.reject("PROVIDER_QNN_SIMULATION_FAILED", e.message, e)
    }
  }

  override fun getDebugQnnSimulation(promise: Promise) {
    val sim = qnnSimulation
    promise.resolve(
      if (sim == null) "" else listOfNotNull(
        sim.socModel?.let { "soc=$it" },
        sim.socManufacturer?.let { "manufacturer=$it" },
        sim.androidApi?.let { "api=$it" },
        sim.runtime?.let { "runtime=$it" },
      ).joinToString(";")
    )
  }

  /**
   * Prepares the process for the QNN runtime: ADSP_LIBRARY_PATH (the app's skel directory, then the
   * app's native library directory, then the system entries) and the Qualcomm libraries kept
   * loaded. The device is not judged here (JS does that first). A missing library is a result.
   */
  override fun prepareQnnRuntime(skelDir: String?, promise: Promise) {
    val skel = try {
      com.sherpaonnx.provider.QnnRuntime.skelDirOrNull(skelDir)
    } catch (e: IllegalArgumentException) {
      promise.reject("PROVIDER_INVALID_REQUEST", e.message, e)
      return
    }
    runDetect(promise, "PROVIDER_QNN_RUNTIME_FAILED") {
      try {
        val json = nativePrepareQnnRuntime(skel, reactApplicationContext.applicationInfo.nativeLibraryDir)
        promise.resolve(qnnRuntimeResultToMap(com.sherpaonnx.provider.QnnRuntime.parse(json)))
      } catch (e: Exception) {
        android.util.Log.e(NAME, "prepareQnnRuntime failed", e)
        promise.reject("PROVIDER_QNN_RUNTIME_FAILED", "Failed to prepare the QNN runtime: ${e.message}", e)
      }
    }
  }

  /** Asks the QNN runtime whether a Hexagon HTP backend and device can be created (never exits). */
  override fun probeQnnRuntime(promise: Promise) {
    runDetect(promise, "PROVIDER_QNN_RUNTIME_FAILED") {
      try {
        promise.resolve(qnnRuntimeResultToMap(com.sherpaonnx.provider.QnnRuntime.parse(nativeProbeQnnRuntime())))
      } catch (e: Exception) {
        android.util.Log.e(NAME, "probeQnnRuntime failed", e)
        promise.reject("PROVIDER_QNN_RUNTIME_FAILED", "Failed to probe the QNN runtime: ${e.message}", e)
      }
    }
  }

  private fun qnnRuntimeResultToMap(r: com.sherpaonnx.provider.QnnRuntime.Result): com.facebook.react.bridge.WritableMap {
    val map = Arguments.createMap()
    map.putBoolean("ok", r.ok)
    map.putString("reason", r.reason)
    r.message?.let { map.putString("message", it) }
    r.buildId?.let { map.putString("buildId", it) }
    r.adspLibraryPath?.let { map.putString("adspLibraryPath", it) }
    r.backendLoaded?.let { map.putBoolean("backendLoaded", it) }
    r.systemLoaded?.let { map.putBoolean("systemLoaded", it) }
    map.putBoolean("simulated", r.simulated)
    return map
  }

  /** NNAPI support through the shared native probe (see [probeProvider]); below API 27 canInit is false. */
  override fun getNnapiSupport(modelBase64: String?, provider: String?, promise: Promise) {
    probeProvider(promise, "NNAPI", "nnapi", modelBase64, provider)
  }

  /** XNNPACK support through the shared native probe (see [probeProvider]). */
  override fun getXnnpackSupport(modelBase64: String?, provider: String?, promise: Promise) {
    probeProvider(promise, "XNNPACK", "xnnpack", modelBase64, provider)
  }

  /**
   * Load embedded ONNX test model from module assets (used for NNAPI/XNNPACK canInit when no modelBase64 is passed).
   */
  private fun loadTestModelFromAssets(assetPath: String): ByteArray? {
    return try {
      reactApplicationContext.assets.open(assetPath).use { it.readBytes() }
    } catch (e: Exception) {
      android.util.Log.w(NAME, "Could not load test model from assets: $assetPath", e)
      null
    }
  }

  /**
   * Core ML support. Android has no Core ML: the native probe answers `platform` (the same answer
   * and the same entry check as iOS).
   */
  override fun getCoreMlSupport(modelBase64: String?, provider: String?, promise: Promise) {
    probeProvider(promise, "COREML", "coreml", modelBase64, provider)
  }

  /**
   * Resolve a bundled app asset relative path to an absolute filesystem path.
   */
  override fun resolveBundledAssetPath(relativePath: String, promise: Promise) {
    assetHelper.resolveBundledAssetPath(relativePath, promise)
  }

  override fun probeArchive(
    sourcePath: String,
    expectedBytes: Double?,
    promise: Promise,
  ) {
    archiveHelper.probeArchive(sourcePath, expectedBytes, promise)
  }

  override fun extractArchive(
    sourcePath: String,
    targetPath: String,
    force: Boolean,
    skipEntries: Double,
    operationId: String,
    showNotificationsEnabled: Boolean?,
    notificationTitle: String?,
    notificationText: String?,
    skipIntegrityProbe: Boolean?,
    promise: Promise,
  ) {
    val notif = extractionNotificationOrNull(
      showNotificationsEnabled,
      notificationTitle,
      notificationText,
    )
    archiveHelper.extract(
      sourcePath,
      targetPath,
      force,
      skipEntries.toInt(),
      operationId,
      promise,
      { bytes, total, percent, entryIndex ->
        emitExtractProgress(operationId, sourcePath, bytes, total, percent, entryIndex)
      },
      notif,
      skipIntegrityProbe == true,
    )
  }

  override fun cancelExtraction(operationId: String, promise: Promise) {
    archiveHelper.cancelOperation(operationId)
    promise.resolve(null)
  }

  override fun computeFileSha256(filePath: String, promise: Promise) {
    archiveHelper.computeFileSha256(filePath, promise)
  }

  override fun startForegroundDownload(
    id: String,
    url: String,
    destination: String,
    headers: ReadableMap?,
    promise: Promise,
  ) {
    try {
      val headerMap = readableMapToStringMap(headers)
      val started =
        ForegroundDownloader.start(
          id = id,
          url = url,
          destination = destination,
          headers = headerMap,
        )
      if (started) {
        promise.resolve(null)
      } else {
        promise.reject("DOWNLOAD_START_FAILED", "Failed to start download $id")
      }
    } catch (e: Exception) {
      promise.reject("DOWNLOAD_START_FAILED", e.message, e)
    }
  }

  override fun pauseForegroundDownload(id: String, promise: Promise) {
    try {
      promise.resolve(ForegroundDownloader.pause(id))
    } catch (e: Exception) {
      promise.reject("DOWNLOAD_PAUSE_FAILED", e.message, e)
    }
  }

  override fun resumeForegroundDownload(id: String, promise: Promise) {
    try {
      promise.resolve(ForegroundDownloader.resume(id))
    } catch (e: Exception) {
      promise.reject("DOWNLOAD_RESUME_FAILED", e.message, e)
    }
  }

  override fun cancelForegroundDownload(id: String, promise: Promise) {
    try {
      promise.resolve(ForegroundDownloader.cancel(id))
    } catch (e: Exception) {
      promise.reject("DOWNLOAD_CANCEL_FAILED", e.message, e)
    }
  }

  // Required by NativeEventEmitter contract.
  override fun addListener(eventName: String) {
    // No-op: RN keeps this for listener bookkeeping on JS side.
  }

  // Required by NativeEventEmitter contract.
  override fun removeListeners(count: Double) {
    // No-op.
  }

  private fun readableMapToStringMap(map: ReadableMap?): Map<String, String> {
    if (map == null) {
      return emptyMap()
    }
    val out = mutableMapOf<String, String>()
    val iterator = map.keySetIterator()
    while (iterator.hasNextKey()) {
      val key = iterator.nextKey()
      if (map.getType(key) == com.facebook.react.bridge.ReadableType.String) {
        map.getString(key)?.let { out[key] = it }
      }
    }
    return out
  }

  private fun emitExtractProgress(
    operationId: String,
    sourcePath: String,
    bytes: Long,
    totalBytes: Long,
    percent: Double,
    entryIndex: Int,
  ) {
    val eventEmitter = reactApplicationContext
      .getJSModule(DeviceEventManagerModule.RCTDeviceEventEmitter::class.java)
    val payload = Arguments.createMap()
    payload.putString("operationId", operationId)
    payload.putString("sourcePath", sourcePath)
    payload.putDouble("bytes", bytes.toDouble())
    payload.putDouble("totalBytes", totalBytes.toDouble())
    payload.putDouble("percent", percent)
    payload.putInt("entryIndex", entryIndex)
    eventEmitter.emit("extractArchiveProgress", payload)
  }

  /** Null when extraction notifications are disabled (`showNotificationsEnabled == false`). */
  private fun extractionNotificationOrNull(
    showNotificationsEnabled: Boolean?,
    notificationTitle: String?,
    notificationText: String?,
  ): SherpaOnnxExtractionNotificationHelper? {
    return SherpaOnnxExtractionNotificationHelper.maybeCreate(
      reactApplicationContext,
      showNotificationsEnabled,
      notificationTitle,
      notificationText,
    )
  }

  /**
   * Resolve asset path - copy from assets to internal storage if needed
   * Preserves the directory structure from assets (e.g., test_wavs/ stays as test_wavs/)
   */

  /**
   * Detect STT model type and structure without initializing the recognizer.
   */
  override fun detectSttModel(
    modelDir: String,
    assetName: String?,
    modelType: String?,
    quantization: String?,
    debug: Boolean?,
    promise: Promise
  ) {
    runDetect(promise, "STT_DETECT_FAILED") {
      try {
        val result = Companion.nativeDetectSttModel(
          modelDir,
          assetName,
          modelType ?: "auto",
          quantization,
          debug ?: false
        )
        if (result == null) {
          android.util.Log.e(NAME, "STT_DETECT_FAILED: STT model detection returned null")
          promise.reject("STT_DETECT_FAILED", "STT model detection returned null")
          return@runDetect
        }
        val success = result["success"] as? Boolean ?: false
        val isStreaming = result["isStreaming"] as? Boolean ?: false
        val isHardwareSpecificUnsupported = result["isHardwareSpecificUnsupported"] as? Boolean ?: false
        val detectedModels = result["detectedModels"] as? ArrayList<*>
          ?: arrayListOf<HashMap<String, String>>()
        val modelTypeStr = result["modelType"] as? String
        val detectionSources = result["detectionSources"] as? ArrayList<*>
        val languages = result["languages"] as? ArrayList<*>
        val quantization = result["quantization"] as? String
        val error = result["error"] as? String

        val resultMap = Arguments.createMap()
        resultMap.putBoolean("success", success)
        resultMap.putBoolean("isStreaming", isStreaming)
        resultMap.putBoolean("isHardwareSpecificUnsupported", isHardwareSpecificUnsupported)
        val modelsArray = Arguments.createArray()
        for (model in detectedModels) {
          val modelMap = model as? HashMap<*, *>
          if (modelMap != null) {
            val entry = Arguments.createMap()
            entry.putString("type", modelMap["type"] as? String ?: "")
            entry.putString("modelDir", modelMap["modelDir"] as? String ?: "")
            modelsArray.pushMap(entry)
          }
        }
        resultMap.putArray("detectedModels", modelsArray)
        if (modelTypeStr != null) {
          resultMap.putString("modelType", modelTypeStr)
        }
        if (!error.isNullOrBlank()) {
          resultMap.putString("error", error)
        }
        if (detectionSources != null && detectionSources.isNotEmpty()) {
          val sourceArray = Arguments.createArray()
          for (source in detectionSources) {
            if (source is String && source.isNotBlank()) {
              sourceArray.pushString(source)
            }
          }
          resultMap.putArray("detectionSources", sourceArray)
        }
        if (languages != null && languages.isNotEmpty()) {
          val languagesArray = Arguments.createArray()
          for (lang in languages) {
            if (lang is String && lang.isNotBlank()) {
              languagesArray.pushString(lang)
            }
          }
          resultMap.putArray("languages", languagesArray)
        }
        if (!quantization.isNullOrBlank()) {
          resultMap.putString("quantization", quantization)
        }
        promise.resolve(resultMap)
      } catch (e: Exception) {
        android.util.Log.e(NAME, "STT_DETECT_FAILED: STT model detection failed: ${e.message}", e)
        promise.reject("STT_DETECT_FAILED", "STT model detection failed: ${e.message}", e)
      }
    }
  }

  /**
   * Initialize Speech-to-Text (STT) with model directory.
   */
  override fun initializeStt(
    instanceId: String,
    options: ReadableMap,
    promise: Promise
  ) {
    runOffModuleInit("stt:$instanceId", promise, "STT_INIT_FAILED") { initPromise ->
      sttHelper.initializeStt(instanceId, options, initPromise)
    }
  }

  /**
   * Release STT resources.
   */
  override fun destroyStt(instanceId: String, promise: Promise) {
    runOffModuleThread("stt:$instanceId", promise, "STT_DESTROY_FAILED") {
      sttHelper.destroyStt(instanceId, promise)
    }
  }

  // ==================== Online (streaming) STT Methods ====================

  override fun initializeStreamingStt(instanceId: String, options: ReadableMap, promise: Promise) {
    runOffModuleInit("streamingStt:$instanceId", promise, "STT_INIT_FAILED") { initPromise ->
      onlineSttHelper.initializeStreamingStt(instanceId, options, initPromise)
    }
  }

  override fun destroyStreamingStt(instanceId: String, promise: Promise) {
    runOffModuleThread("streamingStt:$instanceId", promise, "STT_DESTROY_FAILED") {
      onlineSttHelper.destroyStreamingStt(instanceId, promise)
    }
  }

  override fun startSttPipeline(
    instanceId: String,
    audioInLiveBufferId: String,
    textOutLiveBufferId: String,
    chunkSize: Double?,
    promise: Promise
  ) {
    runOffModuleThread("streamingStt:$instanceId", promise, "PIPELINE_FAILED") {
      onlineSttHelper.startSttPipeline(
        instanceId = instanceId,
        audioInLiveBufferId = audioInLiveBufferId,
        textOutLiveBufferId = textOutLiveBufferId,
        chunkSize = chunkSize?.toInt(),
        promise = promise,
      )
    }
  }

  override fun startSttOfflineLivePipeline(
    instanceId: String,
    audioInLiveBufferId: String,
    textOutLiveBufferId: String,
    options: ReadableMap,
    promise: Promise,
  ) {
    runOffModuleThread("stt:$instanceId", promise, "STT_TRANSCRIBE_FAILED") {
      offlineSttLivePipelineHelper.startSttOfflineLivePipeline(
        instanceId = instanceId,
        audioInLiveBufferId = audioInLiveBufferId,
        textOutLiveBufferId = textOutLiveBufferId,
        options = options,
        promise = promise,
      )
    }
  }

  // ==================== Pipeline Audio Buffers ====================

  // Map of operationId → cancel flag for active decode operations
  private val decodeCancelFlags = java.util.concurrent.ConcurrentHashMap<String, java.util.concurrent.atomic.AtomicBoolean>()

  /**
   * Mirrors [cancelFlag] into the native std::atomic<bool> at [cancelFlagAddr].
   * Writes the native flag only on a real cancel, never on interrupt, and must be
   * stopped via [stopNativeCancelBridge] before nativeFreeCancelFlag.
   */
  private fun startNativeCancelBridge(
    cancelFlag: java.util.concurrent.atomic.AtomicBoolean,
    cancelFlagAddr: Long,
    operationId: String,
  ): Thread {
    val checker = Thread {
      var interrupted = false
      while (!cancelFlag.get()) {
        try {
          Thread.sleep(50)
        } catch (_: InterruptedException) {
          interrupted = true
          break
        }
      }
      if (!interrupted && cancelFlag.get()) {
        android.util.Log.i("SherpaOnnx:cancel", "bridge set op=$operationId")
        nativeSetCancelFlag(cancelFlagAddr, true)
      }
    }
    checker.isDaemon = true
    checker.start()
    return checker
  }

  private fun stopNativeCancelBridge(checker: Thread, operationId: String) {
    checker.interrupt()
    var callerInterrupted = false
    while (checker.isAlive) {
      try {
        checker.join()
      } catch (_: InterruptedException) {
        callerInterrupted = true
      }
    }
    if (callerInterrupted) Thread.currentThread().interrupt()
  }
  // Map of ingestId → ingest status for active file ingest operations
  private val fileIngestStatuses = java.util.concurrent.ConcurrentHashMap<String, FileIngestStatus>()
  private val decodeExecutor = java.util.concurrent.Executors.newCachedThreadPool { runnable ->
    Thread(runnable, "sherpa-audio-decode").apply { isDaemon = true }
  }
  // Live image buffer writes (append, single-image ingest, finalize): off the
  // module queue, one after the other in call order, as they ran there.
  private val liveImageExecutor = java.util.concurrent.Executors.newSingleThreadExecutor { runnable ->
    Thread(runnable, "sherpa-live-image").apply { isDaemon = true }
  }

  // Model init and unload: a model load takes seconds (14 s for a streaming model on a
  // low-end phone) and must not hold the native module thread. Same instance = one at a
  // time in call order, so an unload never races the load it follows.
  private val modelLifecycleRunner = com.sherpaonnx.lifecycle.InstanceSerialRunner(
    "sherpa-model-lifecycle",
  ) { t -> android.util.Log.e(NAME, "model lifecycle task failed: ${t.message}", t) }

  /**
   * Runs [block] (which settles [promise] itself) off the module thread. [failCode] is only
   * used if something escapes the block, e.g. an OutOfMemoryError during a model load, so the
   * promise still settles.
   */
  /**
   * [runOffModuleThread] for an engine init: the block gets a promise whose rejections all carry
   * `userInfo.attempts` (see [InitRejectionPromise]).
   */
  private fun runOffModuleInit(key: String, promise: Promise, failCode: String, block: (Promise) -> Unit) {
    val initPromise = InitRejectionPromise(promise)
    runOffModuleThread(key, initPromise, failCode) { block(initPromise) }
  }

  private fun runOffModuleThread(key: String, promise: Promise, failCode: String, block: () -> Unit) {
    val accepted = modelLifecycleRunner.run(key) {
      try {
        block()
      } catch (t: Throwable) {
        android.util.Log.e(NAME, "$failCode: ${t.message}", t)
        promise.reject(failCode, "${t.message}", t)
      }
    }
    if (!accepted) promise.reject(failCode, "module is shutting down")
  }

  // Model detection and capability probes read and sometimes load model files (seconds on a
  // weak phone); they run here so they never hold the native module thread.
  private val detectExecutor = java.util.concurrent.Executors.newCachedThreadPool { runnable ->
    Thread(runnable, "sherpa-model-detect").apply { isDaemon = true }
  }

  private fun runDetect(promise: Promise, failCode: String, block: () -> Unit) {
    try {
      detectExecutor.execute {
        try {
          block()
        } catch (t: Throwable) {
          android.util.Log.e(NAME, "$failCode: ${t.message}", t)
          promise.reject(failCode, "${t.message}", t)
        }
      }
    } catch (e: java.util.concurrent.RejectedExecutionException) {
      promise.reject(failCode, "module is shutting down")
    }
  }

  private data class FileIngestStatus(
    @Volatile var isRunning: Boolean = true,
    @Volatile var framesIngested: Long = 0,
    @Volatile var totalFramesEstimate: Long = 0,
    @Volatile var percent: Int = 0,
    @Volatile var error: String? = null,
    /** Set by the prune pass the first time it sees the ingest finished. */
    @Volatile var finishedSeenAtMs: Long = 0,
  )

  /** A finished ingest's status stays readable for [FINISHED_INGEST_RETENTION_MS], then it is dropped. */
  private fun pruneFinishedIngests() {
    val now = android.os.SystemClock.elapsedRealtime()
    fileIngestStatuses.entries.removeIf { (_, status) ->
      if (status.isRunning) return@removeIf false
      if (status.finishedSeenAtMs == 0L) status.finishedSeenAtMs = now
      now - status.finishedSeenAtMs > FINISHED_INGEST_RETENTION_MS
    }
  }

  private fun emitDecodeProgress(
    operationId: String,
    framesDecoded: Long,
    totalFramesEstimate: Long,
    percent: Int,
    sourceSampleRate: Int,
    sourceChannels: Int,
  ) {
    try {
      val payload = Arguments.createMap()
      payload.putString("operationId", operationId)
      payload.putDouble("framesDecoded", framesDecoded.toDouble())
      payload.putDouble("totalFramesEstimate", totalFramesEstimate.toDouble())
      payload.putInt("percent", percent)
      payload.putInt("sourceSampleRate", sourceSampleRate)
      payload.putInt("sourceChannels", sourceChannels)
      reactApplicationContext
        .getJSModule(DeviceEventManagerModule.RCTDeviceEventEmitter::class.java)
        .emit("decodeProgress", payload)
    } catch (t: Throwable) {
      Log.w("SherpaOnnxDecode", "emit decodeProgress failed: ${t.message}")
    }
  }

  private fun emitAudioSaveProgress(
    operationId: String,
    phase: String,
    framesProcessed: Long,
    totalFramesEstimate: Long,
    percent: Int,
  ) {
    try {
      val payload = Arguments.createMap()
      payload.putString("operationId", operationId)
      payload.putString("phase", phase)
      payload.putDouble("framesProcessed", framesProcessed.toDouble())
      payload.putDouble("totalFramesEstimate", totalFramesEstimate.toDouble())
      payload.putInt("percent", percent)
      reactApplicationContext
        .getJSModule(DeviceEventManagerModule.RCTDeviceEventEmitter::class.java)
        .emit("audioSaveProgress", payload)
    } catch (t: Throwable) {
      Log.w("SherpaOnnxEncode", "emit audioSaveProgress failed: ${t.message}")
    }
  }

  /** One throttled `audioSaveProgress` reporter per save operation (see [AudioSaveProgressReporter]). */
  private fun newAudioSaveProgressReporter(operationId: String) =
    com.sherpaonnx.audio.AudioSaveProgressReporter { phase, frames, total, percent ->
      emitAudioSaveProgress(operationId, phase, frames, total, percent)
    }

  private fun emitImageFromVideoProgress(
    operationId: String,
    percent: Int,
    completed: Int,
    total: Int,
    ptsUs: Long,
  ) {
    try {
      val payload = Arguments.createMap()
      payload.putString("operationId", operationId)
      payload.putInt("percent", percent)
      payload.putInt("completed", completed)
      payload.putInt("total", total)
      payload.putDouble("ptsUs", ptsUs.toDouble())
      reactApplicationContext
        .getJSModule(DeviceEventManagerModule.RCTDeviceEventEmitter::class.java)
        .emit("decodeProgress", payload)
    } catch (t: Throwable) {
      Log.w("SherpaOnnx:video", "emit image-from-video progress failed: ${t.message}")
    }
  }

  private fun emitVideoExportProgress(
    operationId: String,
    percent: Int,
    encodedUs: Long,
    phase: String,
  ) {
    try {
      val payload = Arguments.createMap()
      payload.putString("operationId", operationId)
      payload.putInt("percent", percent)
      payload.putDouble("encodedUs", encodedUs.toDouble())
      payload.putString("phase", phase)
      reactApplicationContext
        .getJSModule(DeviceEventManagerModule.RCTDeviceEventEmitter::class.java)
        .emit("decodeProgress", payload)
    } catch (t: Throwable) {
      Log.w("SherpaOnnx:video", "emit video.export progress failed: ${t.message}")
    }
  }

  private fun emitVideoAudioExtractProgress(
    operationId: String,
    percent: Int,
    decodedUs: Long,
  ) {
    try {
      val payload = Arguments.createMap()
      payload.putString("operationId", operationId)
      payload.putInt("percent", percent)
      payload.putDouble("decodedUs", decodedUs.toDouble())
      reactApplicationContext
        .getJSModule(DeviceEventManagerModule.RCTDeviceEventEmitter::class.java)
        .emit("decodeProgress", payload)
    } catch (t: Throwable) {
      Log.w("SherpaOnnx:video", "emit video.audio extract progress failed: ${t.message}")
    }
  }

  private fun emitDecodeComplete(
    operationId: String,
    success: Boolean,
    error: String? = null,
    errorCode: String? = null,
    totalFramesIngested: Long = 0,
    sourceSampleRate: Int = 0,
    sourceChannels: Int = 0,
    autoFinalized: Boolean = false,
  ) {
    try {
      val payload = Arguments.createMap()
      payload.putString("operationId", operationId)
      payload.putBoolean("success", success)
      payload.putDouble("totalFramesIngested", totalFramesIngested.toDouble())
      payload.putInt("sourceSampleRate", sourceSampleRate)
      payload.putInt("sourceChannels", sourceChannels)
      payload.putBoolean("autoFinalized", autoFinalized)
      if (error != null) payload.putString("error", error)
      if (errorCode != null) payload.putString("errorCode", errorCode)
      Log.i(
        "SherpaOnnxDecode",
        "emit decodeComplete op=$operationId success=$success thread=${Thread.currentThread().name}",
      )
      reactApplicationContext
        .getJSModule(DeviceEventManagerModule.RCTDeviceEventEmitter::class.java)
        .emit("decodeComplete", payload)
    } catch (t: Throwable) {
      Log.w("SherpaOnnxDecode", "emit decodeComplete failed: ${t.message}")
    }
  }

  private data class DecodableSource(
    val path: String?,
    val fd: Int,
    val tempFile: File? = null,
    /** FFmpeg demuxer hint (e.g. original display name when path is extensionless). */
    val pathHint: String? = null,
  )

  private fun logDecodeDiag(message: String) {
    if ((reactApplicationContext.applicationInfo.flags and ApplicationInfo.FLAG_DEBUGGABLE) == 0) {
      return
    }
    android.util.Log.i("SherpaOnnxDecode", message)
  }

  private fun sourcePathHint(source: ReadableMap?): String? {
    if (source == null) {
      return null
    }
    source.getString("displayName")?.trim()?.takeIf { it.isNotEmpty() }?.let { return it }
    return when (source.getString("kind")) {
      "contentUri", "securityScoped" -> {
        val uriStr = source.getString("uri")?.trim()?.takeIf { it.isNotEmpty() } ?: return null
        displayNameFromContentUri(Uri.parse(uriStr))
      }
      else -> null
    }
  }

  private fun displayNameFromContentUri(uri: Uri): String? {
    return try {
      reactApplicationContext.contentResolver
        .query(uri, arrayOf(OpenableColumns.DISPLAY_NAME), null, null, null)
        ?.use { cursor ->
          if (!cursor.moveToFirst()) {
            return@use null
          }
          val idx = cursor.getColumnIndex(OpenableColumns.DISPLAY_NAME)
          if (idx < 0) {
            return@use null
          }
          cursor.getString(idx)?.trim()?.takeIf { it.isNotEmpty() }
        }
    } catch (_: Exception) {
      null
    }
  }

  private fun extensionFromFileName(fileName: String): String? {
    val dot = fileName.lastIndexOf('.')
    if (dot < 0 || dot == fileName.length - 1) {
      return null
    }
    val ext = fileName.substring(dot + 1).lowercase(Locale.US)
    return ext.takeIf { it.isNotEmpty() && ext.length <= 8 }
  }

  private fun decodeTempFileName(displayName: String?): String {
    val base = "decode_stream_${java.util.UUID.randomUUID()}"
    val ext = displayName?.let { extensionFromFileName(it) }
    return if (ext != null) "$base.$ext" else base
  }

  private fun resolveDecodableSource(
    handle: com.sherpaonnx.fileio.FileIOResolver.ReadHandle,
    source: ReadableMap? = null,
  ): DecodableSource {
    val jsDisplayName = source?.getString("displayName")?.trim()?.takeIf { it.isNotEmpty() }
    val displayName = source?.let { sourcePathHint(it) }
    logDecodeDiag(
      "resolveDecodableSource: kind=${source?.getString("kind")} " +
        "uri=${source?.getString("uri")} jsDisplayName=$jsDisplayName pathHint=$displayName " +
        "handle=${handle.javaClass.simpleName}",
    )
    val resolved = when (handle) {
      is com.sherpaonnx.fileio.FileIOResolver.ReadHandle.FilePath -> {
        val file = handle.file
        val fileExt = extensionFromFileName(file.name)
        val hintExt = displayName?.let { extensionFromFileName(it) }
        if (fileExt == null && hintExt != null) {
          val tmpFile = File(
            reactApplicationContext.cacheDir,
            decodeTempFileName(displayName),
          )
          try {
            file.inputStream().use { input ->
              tmpFile.outputStream().use { output ->
                input.copyTo(output, 65536)
              }
            }
          } catch (e: Exception) {
            try { tmpFile.delete() } catch (_: Exception) {}
            throw FileIOException(
              FileIOErrorCodes.READ_FAILED,
              "Failed to materialize extensionless path for decode",
              e,
            )
          }
          DecodableSource(
            path = tmpFile.absolutePath,
            fd = -1,
            tempFile = tmpFile,
            pathHint = displayName,
          )
        } else {
          DecodableSource(path = file.absolutePath, fd = -1, pathHint = displayName)
        }
      }
      is com.sherpaonnx.fileio.FileIOResolver.ReadHandle.FileDescriptor -> {
        val statSize = handle.pfd.statSize
        logDecodeDiag(
          "resolveDecodableSource.fileDescriptor statSize=$statSize fd=${handle.pfd.fd}",
        )
        DecodableSource(path = null, fd = handle.pfd.fd, pathHint = displayName)
      }
      is com.sherpaonnx.fileio.FileIOResolver.ReadHandle.Stream -> {
        val tmpFile = File(
          reactApplicationContext.cacheDir,
          decodeTempFileName(displayName)
        )
        try {
          tmpFile.outputStream().use { out ->
            handle.inputStream.copyTo(out, 65536)
          }
        } catch (e: Exception) {
          try { tmpFile.delete() } catch (_: Exception) {}
          throw FileIOException(
            FileIOErrorCodes.READ_FAILED,
            "Failed to materialize stream source for decode",
            e
          )
        }
        DecodableSource(
          path = tmpFile.absolutePath,
          fd = -1,
          tempFile = tmpFile,
          pathHint = displayName,
        )
      }
    }
    logDecodeDiag(
      "resolveDecodableSource.result path=${resolved.path} fd=${resolved.fd} " +
        "pathHint=${resolved.pathHint} temp=${resolved.tempFile?.absolutePath}",
    )
    return resolved
  }

  /** Path string passed to native decode/probe (filesystem path or demuxer hint for fd-only). */
  private fun nativePathArg(decodable: DecodableSource): String? {
    return decodable.path ?: decodable.pathHint
  }

  private fun emitVisualizationProgress(
    operationId: String,
    phase: String,
    phasePercent: Double,
    framesDecoded: Long = 0,
    totalFramesEstimate: Long = 0,
    stftWindowsDone: Long = 0,
    stftWindowsTotal: Long = 0,
  ) {
    try {
      val eventEmitter = reactApplicationContext
        .getJSModule(DeviceEventManagerModule.RCTDeviceEventEmitter::class.java)
      val payload = Arguments.createMap()
      payload.putString("operationId", operationId)
      payload.putString("phase", phase)
      payload.putDouble("phasePercent", phasePercent.coerceIn(0.0, 1.0))
      payload.putDouble("framesDecoded", framesDecoded.toDouble())
      payload.putDouble("totalFramesEstimate", totalFramesEstimate.toDouble())
      payload.putDouble("stftWindowsDone", stftWindowsDone.toDouble())
      payload.putDouble("stftWindowsTotal", stftWindowsTotal.toDouble())
      eventEmitter.emit("visualizationProgress", payload)
    } catch (_: Exception) {
      // Ignore event emission failures (e.g. bridge teardown)
    }
  }

  private fun makeVisualizationProgressCallback(
    operationId: String?,
  ): VisualizationProgressCallback? {
    val opId = operationId?.trim().orEmpty()
    if (opId.isEmpty()) {
      return null
    }
    return object : VisualizationProgressCallback {
      override fun onVisualizationProgress(
        phase: String,
        phasePercent: Double,
        framesDecoded: Long,
        totalFramesEstimate: Long,
        stftWindowsDone: Long,
        stftWindowsTotal: Long,
      ) {
        emitVisualizationProgress(
          opId,
          phase,
          phasePercent,
          framesDecoded,
          totalFramesEstimate,
          stftWindowsDone,
          stftWindowsTotal,
        )
      }
    }
  }

  private data class VisualizationOptions(
    val barCount: Int,
    val minHz: Double,
    val maxHz: Double,
    val fftSize: Int,
    val hopSize: Int,
    val aggregateCode: Int,
    val includeTimeline: Boolean,
    val frameCount: Int,
    val frameDurationUs: Double,
    val maxAnalysisDurationUs: Double,
    val levelsMaxStftFrames: Int,
    val analysisSampleRateHz: Double,
    val progressOperationId: String? = null,
  )

  private fun visualizationDecodeTargetSampleRate(options: VisualizationOptions): Int {
    val rate = options.analysisSampleRateHz.toInt()
    return if (rate > 0) rate else 0
  }

  private fun parseOptionalNumber(options: ReadableMap, key: String): Double? {
    if (!options.hasKey(key) || options.isNull(key)) {
      return null
    }
    val value = options.getDouble(key)
    if (!value.isFinite()) {
      throw com.sherpaonnx.errors.NativeCodedException("AUDIO_VISUALIZATION_INVALID_OPTIONS", "$key must be a finite number")
    }
    return value
  }

  private fun parseVisualizationOptions(options: ReadableMap): VisualizationOptions {
    val kind = options.getString("kind") ?: "spectrum_bars"
    if (kind != "spectrum_bars") {
      throw com.sherpaonnx.errors.NativeCodedException("AUDIO_VISUALIZATION_INVALID_OPTIONS", "kind must be 'spectrum_bars'")
    }

    val timeAggregate = options.getString("timeAggregate") ?: "max_hold"
    val aggregateCode = when (timeAggregate) {
      "max_hold" -> 0
      "mean" -> 1
      else -> -1
    }
    if (aggregateCode < 0) {
      throw com.sherpaonnx.errors.NativeCodedException("AUDIO_VISUALIZATION_INVALID_OPTIONS", "timeAggregate must be 'max_hold' or 'mean'")
    }

    val requestedBars = if (options.hasKey("barCount") && !options.isNull("barCount")) {
      options.getDouble("barCount").toInt()
    } else {
      96
    }
    val barCount = requestedBars.coerceIn(8, 512)

    val minHz = if (options.hasKey("minHz") && !options.isNull("minHz")) {
      options.getDouble("minHz").coerceAtLeast(10.0)
    } else {
      60.0
    }

    val maxHz = if (options.hasKey("maxHz") && !options.isNull("maxHz")) {
      options.getDouble("maxHz")
    } else {
      0.0
    }

    val frameCountRaw =
      if (options.hasKey("frameCount") && !options.isNull("frameCount")) {
        parseOptionalNumber(options, "frameCount") ?: 0.0
      } else {
        0.0
      }
    val hasFrameCount = frameCountRaw > 0.0
    val hasFrameDuration =
      options.hasKey("frameDurationUs") && !options.isNull("frameDurationUs")
    val includeTimeline =
      (options.hasKey("includeTimeline") && !options.isNull("includeTimeline") &&
        options.getBoolean("includeTimeline")) || hasFrameCount || hasFrameDuration

    var frameCount = 0
    if (hasFrameCount) {
      frameCount = frameCountRaw.toInt()
      if (frameCount < 8 || frameCount > 512) {
        throw com.sherpaonnx.errors.NativeCodedException("AUDIO_VISUALIZATION_INVALID_OPTIONS", "frameCount must be between 8 and 512")
      }
    }

    var frameDurationUs = 0.0
    if (frameCount <= 0 && hasFrameDuration) {
      val raw = parseOptionalNumber(options, "frameDurationUs") ?: 0.0
      frameDurationUs = raw
      if (frameDurationUs < 50_000.0 || frameDurationUs > 10_000_000.0) {
        throw com.sherpaonnx.errors.NativeCodedException("AUDIO_VISUALIZATION_INVALID_OPTIONS", "frameDurationUs must be between 50000 and 10000000")
      }
    }

    if (includeTimeline && frameCount <= 0 && frameDurationUs <= 0.0) {
      frameDurationUs = 500_000.0
    }

    val maxAnalysisDurationUs =
      (parseOptionalNumber(options, "maxAnalysisDurationUs") ?: 0.0).coerceAtLeast(0.0)

    val levelsMaxStftFrames =
      if (!includeTimeline) {
        val raw =
          if (options.hasKey("levelsMaxStftFrames") && !options.isNull("levelsMaxStftFrames")) {
            parseOptionalNumber(options, "levelsMaxStftFrames")?.toInt() ?: 1024
          } else {
            1024
          }
        raw.coerceIn(64, 4096)
      } else {
        0
      }

    val analysisSampleRateHz =
      if (options.hasKey("analysisSampleRateHz") && !options.isNull("analysisSampleRateHz")) {
        val raw = parseOptionalNumber(options, "analysisSampleRateHz") ?: 0.0
        when {
          raw == 0.0 -> 0.0
          raw in 4000.0..96000.0 -> raw
          else ->
            throw com.sherpaonnx.errors.NativeCodedException("AUDIO_VISUALIZATION_INVALID_OPTIONS", "analysisSampleRateHz must be 0 or between 4000 and 96000")
        }
      } else {
        0.0
      }

    val progressOperationId =
      options.getString("progressOperationId")?.trim()?.takeIf { it.isNotEmpty() }

    return VisualizationOptions(
      barCount = barCount,
      minHz = minHz,
      maxHz = maxHz,
      fftSize = 2048,
      hopSize = 1024,
      aggregateCode = aggregateCode,
      includeTimeline = includeTimeline,
      frameCount = frameCount,
      frameDurationUs = frameDurationUs,
      maxAnalysisDurationUs = maxAnalysisDurationUs,
      levelsMaxStftFrames = levelsMaxStftFrames,
      analysisSampleRateHz = analysisSampleRateHz,
      progressOperationId = progressOperationId,
    )
  }

  private fun normalizeVisualizationNativeResult(
    nativeResult: HashMap<String, Any>,
    fallbackBarCount: Int,
  ): com.facebook.react.bridge.WritableMap {
    val sampleRate = (nativeResult["sampleRate"] as? Int) ?: 0
    val durationUs = when (val value = nativeResult["durationUs"]) {
      is Long -> value.toDouble()
      is Int -> value.toDouble()
      is Double -> value
      is Float -> value.toDouble()
      else -> 0.0
    }
    val nativeBarCount = ((nativeResult["barCount"] as? Int) ?: fallbackBarCount)
      .coerceAtLeast(1)
    val frameCount = ((nativeResult["frameCount"] as? Int) ?: 0)
      .coerceAtLeast(0)
    val frameDurationUs = when (val value = nativeResult["frameDurationUs"]) {
      is Double -> value
      is Float -> value.toDouble()
      is Int -> value.toDouble()
      is Long -> value.toDouble()
      else -> 0.0
    }.coerceAtLeast(0.0)
    val framesTransferId = nativeResult["framesTransferId"] as? String

    val rawLevels = nativeResult["levels"]
    val levels = when (rawLevels) {
      is FloatArray -> rawLevels.map { it.toDouble() }
      is DoubleArray -> rawLevels.toList()
      is IntArray -> rawLevels.map { it.toDouble() }
      is ArrayList<*> -> rawLevels.map {
        when (it) {
          is Number -> it.toDouble()
          else -> 0.0
        }
      }
      else -> emptyList()
    }

    val map = Arguments.createMap()
    map.putString("kind", "spectrum_bars")
    map.putInt("sampleRate", sampleRate.coerceAtLeast(0))
    map.putDouble("durationUs", durationUs.coerceAtLeast(0.0))
    map.putInt("barCount", nativeBarCount)
    map.putInt("frameCount", frameCount)
    map.putDouble("frameDurationUs", frameDurationUs)
    if (!framesTransferId.isNullOrBlank()) {
      map.putString("framesTransferId", framesTransferId)
    }

    val levelArray = Arguments.createArray()
    for (i in 0 until nativeBarCount) {
      val raw = if (i < levels.size) levels[i] else 0.0
      levelArray.pushDouble(raw.coerceIn(0.0, 1.0))
    }
    map.putArray("levels", levelArray)
    return map
  }

  private fun computeVisualizationFromOffline(
    bufferId: String,
    options: VisualizationOptions,
    progressCallback: VisualizationProgressCallback? = null,
  ): HashMap<String, Any> {
    val entry = PipelineAudioRegistry.getOffline(bufferId)
      ?: throw com.sherpaonnx.errors.NativeCodedException("AUDIO_BUFFER_NOT_FOUND", "Offline buffer not found: $bufferId")

    val accumulatorPtr = nativeCreateVisualizationAccumulator(
      entry.sampleRate,
      options.barCount,
      options.minHz,
      options.maxHz,
      options.fftSize,
      options.hopSize,
      options.aggregateCode,
      options.includeTimeline,
      options.frameCount,
      options.frameDurationUs,
      options.maxAnalysisDurationUs,
      options.levelsMaxStftFrames,
    )

    if (accumulatorPtr == 0L) {
      throw com.sherpaonnx.errors.NativeCodedException("AUDIO_VISUALIZATION_INTERNAL_ERROR", "Failed to create accumulator")
    }

    try {
      if (!options.includeTimeline) {
        nativeSetVisualizationExpectedTotalSamples(accumulatorPtr, entry.numSamples.toLong())
      }
      if (progressCallback != null) {
        nativeAttachVisualizationProgressCallback(accumulatorPtr, progressCallback)
      }
      val chunk = FloatArray(8192)
      var start = 0
      val total = entry.numSamples
      while (start < total) {
        val maxSamples = minOf(chunk.size, total - start)
        val count = entry.readInto(start, chunk, 0, maxSamples)
        if (count <= 0) break
        nativeFeedVisualizationAccumulator(accumulatorPtr, chunk, count)
        start += count
        if (nativeIsVisualizationAnalysisCapReached(accumulatorPtr)) {
          break
        }
      }

      @Suppress("UNCHECKED_CAST")
      return nativeFinishVisualizationAccumulator(accumulatorPtr)
        as? HashMap<String, Any>
        ?: throw com.sherpaonnx.errors.NativeCodedException("AUDIO_VISUALIZATION_INTERNAL_ERROR", "Null visualization result")
    } finally {
      nativeReleaseVisualizationAccumulator(accumulatorPtr)
    }
  }

  private fun computeVisualizationFromLive(
    liveBufferId: String,
    options: VisualizationOptions,
    progressCallback: VisualizationProgressCallback? = null,
  ): HashMap<String, Any> {
    val live = PipelineAudioRegistry.getLive(liveBufferId)
    if (live == null) {
      if (PipelineAudioRegistry.isInvalidatedLiveBuffer(liveBufferId)) {
        throw com.sherpaonnx.errors.NativeCodedException("AUDIO_BUFFER_INVALIDATED", "Live audio buffer $liveBufferId was moved into an offline buffer and is no longer valid")
      }
      throw com.sherpaonnx.errors.NativeCodedException("AUDIO_BUFFER_NOT_FOUND", "Live buffer not found: $liveBufferId")
    }

    if (live.state != com.sherpaonnx.audio.pipeline.LiveEntry.State.FINISHED) {
      throw com.sherpaonnx.errors.NativeCodedException("AUDIO_INVALID_STATE", "Live buffer must be finalized before visualization")
    }

    val spoolPath = live.spoolFilePath
    if (live.hasActiveSpool && live.spoolFailed) {
      throw com.sherpaonnx.errors.NativeCodedException("AUDIO_TRANSFER_SPOOL_UNAVAILABLE", "A write to the recording's spool file failed, so the file does not hold the whole recording")
    }
    if (live.hasActiveSpool && !spoolPath.isNullOrBlank()) {
      @Suppress("UNCHECKED_CAST")
      return nativeComputeVisualizationProfileFromFile(
        spoolPath,
        -1,
        visualizationDecodeTargetSampleRate(options),
        true,
        8192,
        true,
        options.barCount,
        options.minHz,
        options.maxHz,
        options.fftSize,
        options.hopSize,
        options.aggregateCode,
        options.includeTimeline,
        options.frameCount,
        options.frameDurationUs,
        options.maxAnalysisDurationUs,
        options.levelsMaxStftFrames,
        progressCallback,
      ) as? HashMap<String, Any>
        ?: throw com.sherpaonnx.errors.NativeCodedException("AUDIO_VISUALIZATION_INTERNAL_ERROR", "Null visualization result")
    }

    val accumulatorPtr = nativeCreateVisualizationAccumulator(
      live.sampleRate,
      options.barCount,
      options.minHz,
      options.maxHz,
      options.fftSize,
      options.hopSize,
      options.aggregateCode,
      options.includeTimeline,
      options.frameCount,
      options.frameDurationUs,
      options.maxAnalysisDurationUs,
      options.levelsMaxStftFrames,
    )
    if (accumulatorPtr == 0L) {
      throw com.sherpaonnx.errors.NativeCodedException("AUDIO_VISUALIZATION_INTERNAL_ERROR", "Failed to create accumulator")
    }

    try {
      if (!options.includeTimeline) {
        nativeSetVisualizationExpectedTotalSamples(
          accumulatorPtr,
          live.totalSamplesWritten.toLong()
        )
      }
      if (progressCallback != null) {
        nativeAttachVisualizationProgressCallback(accumulatorPtr, progressCallback)
      }
      val snapshot = live.snapshotRing()
      if (snapshot.isNotEmpty()) {
        val chunk = FloatArray(8192)
        var start = 0
        while (start < snapshot.size) {
          val count = minOf(chunk.size, snapshot.size - start)
          System.arraycopy(snapshot, start, chunk, 0, count)
          nativeFeedVisualizationAccumulator(accumulatorPtr, chunk, count)
          start += count
          if (nativeIsVisualizationAnalysisCapReached(accumulatorPtr)) {
            break
          }
        }
      }

      @Suppress("UNCHECKED_CAST")
      return nativeFinishVisualizationAccumulator(accumulatorPtr)
        as? HashMap<String, Any>
        ?: throw com.sherpaonnx.errors.NativeCodedException("AUDIO_VISUALIZATION_INTERNAL_ERROR", "Null visualization result")
    } finally {
      nativeReleaseVisualizationAccumulator(accumulatorPtr)
    }
  }

  override fun computeAudioVisualizationProfile(
    input: ReadableMap,
    options: ReadableMap,
    promise: Promise,
  ) {
    decodeExecutor.execute {
      var readHandle: com.sherpaonnx.fileio.FileIOResolver.ReadHandle? = null
      var tempSourceFile: File? = null

      try {
        val kind = input.getString("kind")
          ?: throw com.sherpaonnx.errors.NativeCodedException("AUDIO_VISUALIZATION_INVALID_INPUT", "input.kind is required")

        val normalizedOptions = parseVisualizationOptions(options)
        val progressCallback =
          makeVisualizationProgressCallback(normalizedOptions.progressOperationId)

        val nativeResult = when (kind) {
          "offline" -> {
            val bufferId = input.getString("bufferId")
              ?: throw com.sherpaonnx.errors.NativeCodedException("AUDIO_VISUALIZATION_INVALID_INPUT", "offline input requires bufferId")
            computeVisualizationFromOffline(bufferId, normalizedOptions, progressCallback)
          }

          "live" -> {
            val handle = input.getString("handle")
              ?: throw com.sherpaonnx.errors.NativeCodedException("AUDIO_VISUALIZATION_INVALID_INPUT", "live input requires handle")
            computeVisualizationFromLive(handle, normalizedOptions, progressCallback)
          }

          "file" -> {
            val source = input.getMap("source")
              ?: throw com.sherpaonnx.errors.NativeCodedException("AUDIO_VISUALIZATION_INVALID_INPUT", "file input requires source")

            readHandle = fileIOHelper.resolveSource(source)
            val decodableSource = resolveDecodableSource(
              readHandle ?: throw IllegalStateException("Resolved read handle is null"),
              source,
            )
            tempSourceFile = decodableSource.tempFile

            @Suppress("UNCHECKED_CAST")
            nativeComputeVisualizationProfileFromFile(
              nativePathArg(decodableSource),
              decodableSource.fd,
              visualizationDecodeTargetSampleRate(normalizedOptions),
              true,
              8192,
              true,
              normalizedOptions.barCount,
              normalizedOptions.minHz,
              normalizedOptions.maxHz,
              normalizedOptions.fftSize,
              normalizedOptions.hopSize,
              normalizedOptions.aggregateCode,
              normalizedOptions.includeTimeline,
              normalizedOptions.frameCount,
              normalizedOptions.frameDurationUs,
              normalizedOptions.maxAnalysisDurationUs,
              normalizedOptions.levelsMaxStftFrames,
              progressCallback,
            ) as? HashMap<String, Any>
              ?: throw com.sherpaonnx.errors.NativeCodedException("AUDIO_VISUALIZATION_INTERNAL_ERROR", "Null visualization result")
          }

          else -> {
            throw com.sherpaonnx.errors.NativeCodedException("AUDIO_VISUALIZATION_INVALID_INPUT", "unsupported input kind '$kind'")
          }
        }

        promise.resolve(
          normalizeVisualizationNativeResult(nativeResult, normalizedOptions.barCount)
        )
      } catch (e: com.sherpaonnx.fileio.FileIOException) {
        promise.reject(e.code, e.message, e)
      } catch (e: com.sherpaonnx.errors.NativeCodedException) {
        val code = when {
          e.code.regionMatches(0, "AUDIO_", 0, 6) -> e.code
          e.code.regionMatches(0, "DECODE_", 0, 7) -> e.code
          else -> "AUDIO_VISUALIZATION_INTERNAL_ERROR"
        }
        promise.reject(code, e.message, e)
      } catch (e: com.sherpaonnx.audio.pipeline.PipelineAudioException) {
        promise.reject(e.code, e.message, e)
      } catch (e: RuntimeException) {
        promise.reject("AUDIO_VISUALIZATION_INTERNAL_ERROR", e.message, e)
      } catch (e: Exception) {
        promise.reject("AUDIO_VISUALIZATION_INTERNAL_ERROR", e.message, e)
      } finally {
        try { readHandle?.close() } catch (_: Exception) {}
        try { tempSourceFile?.delete() } catch (_: Exception) {}
      }
    }
  }

  override fun saveAudioVisualizationProfile(
    profile: ReadableMap,
    persist: ReadableMap,
    promise: Promise,
  ) {
    decodeExecutor.execute {
      try {
        val destination = persist.getMap("destination")
          ?: throw com.sherpaonnx.errors.NativeCodedException(
            "AUDIO_VISUALIZATION_INVALID_OPTIONS", "persist.destination is required",
          )
        val includeFramesExplicit =
          persist.hasKey("includeFrames") && !persist.isNull("includeFrames")
        val includeFramesFlag =
          if (includeFramesExplicit) persist.getBoolean("includeFrames") else true
        val overwrite =
          if (persist.hasKey("overwrite") && !persist.isNull("overwrite")) {
            persist.getBoolean("overwrite")
          } else {
            false
          }

        val barCount = when {
          profile.hasKey("barCount") && !profile.isNull("barCount") ->
            profile.getInt("barCount")
          else -> 0
        }
        if (barCount <= 0) {
          throw com.sherpaonnx.errors.NativeCodedException(
            "AUDIO_VISUALIZATION_INVALID_PROFILE", "barCount required",
          )
        }
        val sampleRate =
          if (profile.hasKey("sampleRate") && !profile.isNull("sampleRate")) {
            profile.getInt("sampleRate")
          } else {
            0
          }
        val durationUs =
          if (profile.hasKey("durationUs") && !profile.isNull("durationUs")) {
            profile.getDouble("durationUs").toLong()
          } else {
            0L
          }
        val frameCount =
          if (profile.hasKey("frameCount") && !profile.isNull("frameCount")) {
            profile.getInt("frameCount")
          } else {
            0
          }
        val frameDurationUs =
          if (profile.hasKey("frameDurationUs") && !profile.isNull("frameDurationUs")) {
            profile.getDouble("frameDurationUs")
          } else {
            0.0
          }

        val levelsArray = profile.getArray("levels")
          ?: throw com.sherpaonnx.errors.NativeCodedException(
            "AUDIO_VISUALIZATION_INVALID_PROFILE", "levels required",
          )
        val levels = FloatArray(barCount) { i ->
          if (i < levelsArray.size()) {
            levelsArray.getDouble(i).toFloat().coerceIn(0f, 1f)
          } else {
            0f
          }
        }

        val wantFrames = includeFramesFlag && frameCount > 0
        val frames: FloatArray? = if (wantFrames) {
          val framesArray = profile.getArray("frames")
          val expected = frameCount * barCount
          if (framesArray == null || framesArray.size() < expected) {
            throw com.sherpaonnx.errors.NativeCodedException(
              "AUDIO_VISUALIZATION_INVALID_PROFILE", "frames required when includeFrames",
            )
          }
          FloatArray(expected) { i ->
            framesArray.getDouble(i).toFloat().coerceIn(0f, 1f)
          }
        } else {
          null
        }

        val bytes = nativeEncodeVisualizationSidecar(
          sampleRate,
          durationUs,
          barCount,
          levels,
          if (wantFrames) frameCount else 0,
          if (wantFrames) frameDurationUs else 0.0,
          frames,
          wantFrames,
        )

        val written = fileIOHelper.saveBytes(bytes, destination, overwrite, createParentDirectories = true)
        val result = Arguments.createMap()
        result.putString("format", "sherpa_viz_v1")
        result.putString("kind", "spectrum_bars")
        result.putInt("barCount", barCount)
        result.putDouble("durationUs", durationUs.toDouble())
        result.putInt("sampleRate", sampleRate)
        result.putBoolean("hasFrames", wantFrames)
        result.putMap("output", written)
        promise.resolve(result)
      } catch (e: com.sherpaonnx.fileio.FileIOException) {
        promise.reject(e.code, e.message, e)
      } catch (e: com.sherpaonnx.errors.NativeCodedException) {
        val code = when {
          e.code.regionMatches(0, "AUDIO_VISUALIZATION_", 0, 20) -> e.code
          e.code.regionMatches(0, "FILEIO_", 0, 7) -> e.code
          else -> "AUDIO_VISUALIZATION_INTERNAL_ERROR"
        }
        promise.reject(code, e.message, e)
      } catch (e: RuntimeException) {
        promise.reject("AUDIO_VISUALIZATION_INTERNAL_ERROR", e.message, e)
      } catch (e: Exception) {
        promise.reject("AUDIO_VISUALIZATION_INTERNAL_ERROR", e.message, e)
      }
    }
  }

  override fun loadAudioVisualizationProfile(
    source: ReadableMap,
    options: ReadableMap?,
    promise: Promise,
  ) {
    decodeExecutor.execute {
      try {
        val strict =
          if (options != null && options.hasKey("strict") && !options.isNull("strict")) {
            options.getBoolean("strict")
          } else {
            true
          }

        val resolvedSource =
          if (source.hasKey("kind") && source.getString("kind") == "file" && source.hasKey("source")) {
            source.getMap("source")
              ?: throw com.sherpaonnx.errors.NativeCodedException(
                "AUDIO_VISUALIZATION_INVALID_INPUT", "file wrapper requires source",
              )
          } else {
            source
          }

        val bytes = fileIOHelper.readAllBytes(resolvedSource)
        @Suppress("UNCHECKED_CAST")
        val nativeResult = nativeDecodeVisualizationSidecar(bytes, strict)
          as? HashMap<String, Any>
          ?: throw com.sherpaonnx.errors.NativeCodedException("AUDIO_VISUALIZATION_INTERNAL_ERROR", "Null sidecar decode result")

        promise.resolve(normalizeVisualizationNativeResult(nativeResult, 0))
      } catch (e: com.sherpaonnx.fileio.FileIOException) {
        promise.reject(e.code, e.message, e)
      } catch (e: com.sherpaonnx.errors.NativeCodedException) {
        val code = when {
          e.code.regionMatches(0, "AUDIO_VISUALIZATION_", 0, 20) -> e.code
          e.code.regionMatches(0, "FILEIO_", 0, 7) -> e.code
          else -> "AUDIO_VISUALIZATION_INTERNAL_ERROR"
        }
        promise.reject(code, e.message, e)
      } catch (e: RuntimeException) {
        promise.reject("AUDIO_VISUALIZATION_INTERNAL_ERROR", e.message, e)
      } catch (e: Exception) {
        promise.reject("AUDIO_VISUALIZATION_INTERNAL_ERROR", e.message, e)
      }
    }
  }

  override fun decodeFileToOfflineBuffer(
    source: ReadableMap,
    targetSampleRateHz: Double,
    forceMono: Boolean,
    allowDemuxerAutoProbe: Boolean,
    operationId: String,
    promise: Promise,
  ) {
    val cancelFlag = java.util.concurrent.atomic.AtomicBoolean(false)
    decodeCancelFlags[operationId] = cancelFlag

    decodeExecutor.execute {
      var readHandle: com.sherpaonnx.fileio.FileIOResolver.ReadHandle? = null
      var tempSourceFile: File? = null

      try {
        readHandle = fileIOHelper.resolveSource(source)
        val decodableSource = resolveDecodableSource(
          readHandle ?: throw IllegalStateException("Resolved read handle is null"),
          source,
        )
        val sourcePath = decodableSource.path
        val sourceFd = decodableSource.fd
        tempSourceFile = decodableSource.tempFile
        val nativePath = nativePathArg(decodableSource)
        logDecodeDiag(
          "decodeFileToOfflineBuffer: nativePath=$nativePath sourcePath=$sourcePath " +
            "fd=$sourceFd temp=${tempSourceFile?.absolutePath} forceMono=$forceMono " +
            "allowDemuxerAutoProbe=$allowDemuxerAutoProbe targetRate=$targetSampleRateHz",
        )

        val targetRate = if (targetSampleRateHz > 0) targetSampleRateHz.toInt() else 0

        // Use AudioDecodeSession via JNI (C++ FFmpeg + WAV fast path)
        val cancelFlagAddr = nativeAllocateCancelFlag()
        if (cancelFlag.get()) {
          nativeFreeCancelFlag(cancelFlagAddr)
          throw com.sherpaonnx.errors.NativeCodedException("DECODE_CANCELLED", "Operation cancelled")
        }
        // Link our AtomicBoolean to the native flag
        val cancelChecker = startNativeCancelBridge(cancelFlag, cancelFlagAddr, operationId)

        try {
          // Streaming decode: write float32 chunks directly to a temp .f32 file,
          // avoiding any large heap allocation (OOM fix for big files).
          val dir = com.sherpaonnx.audio.pipeline.PipelineAudioRegistry.cacheDir
            ?: reactApplicationContext.cacheDir
          val tmpF32 = java.io.File(dir, "pa_off_decode_${java.util.UUID.randomUUID()}.f32")

          val progressCallback = object {
            @Suppress("unused")
            fun onProgress(
              framesDecoded: Long,
              totalEstimate: Long,
              percent: Int,
              sourceSr: Int,
              sourceCh: Int,
            ) {
              emitDecodeProgress(
                operationId,
                framesDecoded,
                totalEstimate,
                percent,
                sourceSr,
                sourceCh,
              )
            }
          }

          @Suppress("UNCHECKED_CAST")
          val result = nativeDecodeFileToMmapFile(
            nativePath,
            sourceFd,
            targetRate,
            forceMono,
            8192,
            allowDemuxerAutoProbe,
            cancelFlagAddr,
            tmpF32.absolutePath,
            progressCallback,
          ) as? HashMap<String, Any> ?: throw com.sherpaonnx.errors.NativeCodedException("DECODE_INTERNAL_ERROR", "Null result from native decode")

          val numSamples = (result["numSamples"] as? Long)?.toInt() ?: 0
          val srcSampleRate = (result["sourceSampleRate"] as? Int) ?: 0
          val outputRate = if (targetRate > 0) targetRate else srcSampleRate
          val outputChannels = (result["outputChannels"] as? Int)?.takeIf { it > 0 } ?: 1

          if (numSamples <= 0) {
            tmpF32.delete()
            throw com.sherpaonnx.errors.NativeCodedException("DECODE_EMPTY", "No samples decoded")
          }

          val rawSize = numSamples.toLong() * 4
          val threshold = com.sherpaonnx.audio.pipeline.MmapThresholdPolicy.thresholdBytes(
            com.sherpaonnx.audio.pipeline.ThresholdPathType.FILE_ORIGIN
          )
          val entry = if (rawSize >= threshold) {
            // Large file: mmap the temp .f32 directly (zero heap copy)
            com.sherpaonnx.audio.pipeline.PipelineAudioRegistry.createOfflineFromMmapFile(
              tmpF32.absolutePath, numSamples, outputRate, outputChannels
            )
          } else {
            // Small file: read into heap and delete temp file
            val samples = FloatArray(numSamples)
            java.io.RandomAccessFile(tmpF32, "r").use { raf ->
              val buf = java.nio.ByteBuffer.allocate(numSamples * 4).order(java.nio.ByteOrder.LITTLE_ENDIAN)
              raf.channel.read(buf)
              buf.flip()
              buf.asFloatBuffer().get(samples)
            }
            tmpF32.delete()
            com.sherpaonnx.audio.pipeline.PipelineAudioRegistry.createOfflineFromFloatArray(
              samples, outputRate, outputChannels
            )
          }

          promise.resolve(entry.toWritableMap())
        } finally {
          stopNativeCancelBridge(cancelChecker, operationId)
          nativeFreeCancelFlag(cancelFlagAddr)
        }
      } catch (e: com.sherpaonnx.fileio.FileIOException) {
        promise.reject(e.code, e.message, e)
      } catch (e: com.sherpaonnx.errors.NativeCodedException) {
        val code = when {
          e.code == "AUDIO_FILE_WRITE_FAILED" -> "DECODE_INTERNAL_ERROR"
          e.code.regionMatches(0, "DECODE_", 0, 7) -> e.code
          else -> "DECODE_INTERNAL_ERROR"
        }
        promise.reject(code, e.message, e)
      } catch (e: RuntimeException) {
        promise.reject("DECODE_INTERNAL_ERROR", e.message, e)
      } catch (e: Exception) {
        promise.reject("DECODE_INTERNAL_ERROR", e.message, e)
      } finally {
        decodeCancelFlags.remove(operationId)
        try { readHandle?.close() } catch (_: Exception) {}
        try { tempSourceFile?.delete() } catch (_: Exception) {}
      }
    }
  }

  override fun probeAudioFileContainer(source: ReadableMap, promise: Promise) {
    decodeExecutor.execute {
      var readHandle: com.sherpaonnx.fileio.FileIOResolver.ReadHandle? = null
      var tempSourceFile: File? = null

      try {
        readHandle = fileIOHelper.resolveSource(source)
        val decodableSource = resolveDecodableSource(
          readHandle ?: throw IllegalStateException("Resolved read handle is null"),
          source,
        )
        val sourcePath = decodableSource.path
        val sourceFd = decodableSource.fd
        tempSourceFile = decodableSource.tempFile

        @Suppress("UNCHECKED_CAST")
        val result = nativeProbeFileContainer(nativePathArg(decodableSource), sourceFd)
          as? HashMap<String, String>
          ?: throw com.sherpaonnx.errors.NativeCodedException("PROBE_INTERNAL_ERROR", "Native container probe returned null")

        val inputFormatName = result["inputFormatName"]
        val codecName = result["codecName"]
        if (inputFormatName.isNullOrBlank() || codecName.isNullOrBlank()) {
          throw com.sherpaonnx.errors.NativeCodedException("PROBE_INTERNAL_ERROR", "Invalid native container probe result")
        }

        val map = Arguments.createMap()
        map.putString("inputFormatName", inputFormatName)
        map.putString("codecName", codecName)
        promise.resolve(map)
      } catch (e: com.sherpaonnx.fileio.FileIOException) {
        promise.reject(e.code, e.message, e)
      } catch (e: com.sherpaonnx.errors.NativeCodedException) {
        val code = if (e.code.regionMatches(0, "PROBE_", 0, 6)) e.code else "PROBE_INTERNAL_ERROR"
        promise.reject(code, e.message, e)
      } catch (e: RuntimeException) {
        promise.reject("PROBE_INTERNAL_ERROR", e.message, e)
      } catch (e: Exception) {
        promise.reject("PROBE_INTERNAL_ERROR", e.message, e)
      } finally {
        try { readHandle?.close() } catch (_: Exception) {}
        try { tempSourceFile?.delete() } catch (_: Exception) {}
      }
    }
  }

  override fun probeAudioFileDuration(source: ReadableMap, promise: Promise) {
    decodeExecutor.execute {
      var readHandle: com.sherpaonnx.fileio.FileIOResolver.ReadHandle? = null
      var tempSourceFile: File? = null

      try {
        readHandle = fileIOHelper.resolveSource(source)
        val decodableSource = resolveDecodableSource(
          readHandle ?: throw IllegalStateException("Resolved read handle is null"),
          source,
        )
        val sourcePath = decodableSource.path
        val sourceFd = decodableSource.fd
        tempSourceFile = decodableSource.tempFile

        val result = nativeProbeFileDuration(nativePathArg(decodableSource), sourceFd)
          ?: throw com.sherpaonnx.errors.NativeCodedException("PROBE_INTERNAL_ERROR", "Native probe returned null")

        if (result.size < 2) {
          throw com.sherpaonnx.errors.NativeCodedException("PROBE_INTERNAL_ERROR", "Invalid native probe result")
        }

        val durationUs = result[0]
        if (durationUs < 0) {
          throw com.sherpaonnx.errors.NativeCodedException("PROBE_DURATION_UNKNOWN", "Could not determine duration")
        }

        val map = Arguments.createMap()
        map.putDouble("durationUs", durationUs.toDouble())
        map.putBoolean("isExact", result[1] != 0L)
        promise.resolve(map)
      } catch (e: com.sherpaonnx.fileio.FileIOException) {
        promise.reject(e.code, e.message, e)
      } catch (e: com.sherpaonnx.errors.NativeCodedException) {
        val code = if (e.code.regionMatches(0, "PROBE_", 0, 6)) e.code else "PROBE_INTERNAL_ERROR"
        promise.reject(code, e.message, e)
      } catch (e: RuntimeException) {
        promise.reject("PROBE_INTERNAL_ERROR", e.message, e)
      } catch (e: Exception) {
        promise.reject("PROBE_INTERNAL_ERROR", e.message, e)
      } finally {
        try { readHandle?.close() } catch (_: Exception) {}
        try { tempSourceFile?.delete() } catch (_: Exception) {}
      }
    }
  }

  override fun startFileIngestToLiveBuffer(
    liveBufferId: String,
    source: ReadableMap,
    targetSampleRateHz: Double,
    forceMono: Boolean,
    autoFinalize: Boolean,
    backpressure: String,
    allowDemuxerAutoProbe: Boolean,
    operationId: String,
    promise: Promise
  ) {
    val ingestId = "ingest_${java.util.UUID.randomUUID()}"

    // Live buffers are mono-only: interleaved multi-channel PCM would corrupt the ring.
    if (!forceMono) {
      promise.reject(
        com.sherpaonnx.audio.pipeline.PipelineAudioErrorCodes.INVALID_ARGUMENT,
        "forceMono must be true: live buffers are mono-only",
      )
      return
    }

    // Validate buffer exists and is RECORDING before resolving file
    val liveEntry = com.sherpaonnx.audio.pipeline.PipelineAudioRegistry.getLive(liveBufferId)
    if (liveEntry == null) {
      if (com.sherpaonnx.audio.pipeline.PipelineAudioRegistry.isInvalidatedLiveBuffer(liveBufferId)) {
        promise.reject(
          com.sherpaonnx.audio.pipeline.PipelineAudioErrorCodes.BUFFER_INVALIDATED,
          "Live audio buffer $liveBufferId was moved into an offline buffer and is no longer valid"
        )
      } else {
        promise.reject("AUDIO_BUFFER_NOT_FOUND", "Live buffer not found: $liveBufferId")
      }
      return
    }
    if (liveEntry.state != com.sherpaonnx.audio.pipeline.LiveEntry.State.RECORDING) {
      promise.reject(com.sherpaonnx.audio.pipeline.PipelineAudioErrorCodes.BUFFER_NOT_RECORDING, "Live buffer must be in RECORDING state for file ingest")
      return
    }
    val useBackpressure = when (backpressure) {
      "block" -> true
      "none" -> false
      else -> {
        promise.reject(
          com.sherpaonnx.audio.pipeline.PipelineAudioErrorCodes.INVALID_ARGUMENT,
          "backpressure must be 'block' or 'none'"
        )
        return
      }
    }

    // The ingest decodes straight to the live buffer's rate (0 = that rate): the samples are
    // appended as they come, so any other rate would play at the wrong speed.
    if (targetSampleRateHz != 0.0 && targetSampleRateHz != liveEntry.sampleRate.toDouble()) {
      promise.reject(
        com.sherpaonnx.audio.pipeline.PipelineAudioErrorCodes.INVALID_ARGUMENT,
        "targetSampleRateHz must be omitted or equal the live buffer's sample rate " +
          "(${liveEntry.sampleRate} Hz), got $targetSampleRateHz"
      )
      return
    }

    // Ensure spool is active — create a temporary one if the buffer was created without persistencePath
    if (!liveEntry.hasActiveSpool) {
      try {
        val tmpSpoolPath = File(
          reactApplicationContext.cacheDir,
          "ingest_spool_${java.util.UUID.randomUUID()}.wav"
        ).absolutePath
        liveEntry.enableSpool(
          com.sherpaonnx.audio.pipeline.PersistenceConfig(tmpSpoolPath),
          temporary = true
        )
        // The native enable gives up quietly when the file cannot be created or its header
        // written (full disk): without a spool the ingest would drop what the ring evicts.
        if (!liveEntry.hasActiveSpool) {
          promise.reject("AUDIO_SPOOL_CREATE_FAILED", "Failed to create temporary spool for file ingest", null)
          return
        }
      } catch (e: Exception) {
        promise.reject("AUDIO_SPOOL_CREATE_FAILED", "Failed to create temporary spool for file ingest: ${e.message}", e)
        return
      }
    }

    if (!ingestingLiveBuffers.add(liveBufferId)) {
      promise.reject(
        com.sherpaonnx.audio.pipeline.PipelineAudioErrorCodes.INVALID_STATE,
        "A file ingest is already running into live buffer $liveBufferId"
      )
      return
    }

    // Registered after validation, so a rejected start leaves nothing behind.
    val cancelFlag = java.util.concurrent.atomic.AtomicBoolean(false)
    decodeCancelFlags[operationId] = cancelFlag
    val status = FileIngestStatus()
    pruneFinishedIngests()
    fileIngestStatuses[ingestId] = status

    // Resolve file source synchronously, then run decode on background thread
    val readHandle: com.sherpaonnx.fileio.FileIOResolver.ReadHandle
    var sourcePath: String? = null
    var sourceFd: Int = -1
    var tempSourceFile: File? = null
    var nativePath: String? = null
    try {
      readHandle = fileIOHelper.resolveSource(source)
      val decodableSource = resolveDecodableSource(readHandle, source)
      sourcePath = decodableSource.path
      sourceFd = decodableSource.fd
      tempSourceFile = decodableSource.tempFile
      nativePath = nativePathArg(decodableSource)
    } catch (e: com.sherpaonnx.fileio.FileIOException) {
      decodeCancelFlags.remove(operationId)
      fileIngestStatuses.remove(ingestId)
      ingestingLiveBuffers.remove(liveBufferId)
      promise.reject(e.code, e.message, e)
      return
    } catch (e: Exception) {
      decodeCancelFlags.remove(operationId)
      fileIngestStatuses.remove(ingestId)
      ingestingLiveBuffers.remove(liveBufferId)
      promise.reject("DECODE_INTERNAL_ERROR", e.message, e)
      return
    }

    // Resolve promise immediately with ingestId, then run decode on background
    val resultMap = Arguments.createMap()
    resultMap.putString("ingestId", ingestId)
    promise.resolve(resultMap)

    decodeExecutor.execute {
      var cancelFlagAddr = 0L
      var cancelChecker: Thread? = null

      var srcSampleRate = 0
      var srcChannels = 0
      // The completion event goes out after the ingest slot is free (below): a caller that
      // starts the next ingest into this buffer as soon as it sees the event must not meet
      // the old one.
      var completion: (() -> Unit)? = null

      try {
        cancelFlagAddr = nativeAllocateCancelFlag()
        cancelChecker = startNativeCancelBridge(cancelFlag, cancelFlagAddr, operationId)

        // Decode and resample straight to the live buffer's rate.
        val targetRate = liveEntry.sampleRate

        // Streaming decode: chunks are appended to live buffer as they arrive
        val chunkCallback = object {
          fun onChunk(samples: FloatArray, frameCount: Int) {
            if (cancelFlag.get()) return
            try {
              val outcome = liveEntry.tryAppendSamplesCounted(
                samples,
                liveEntry.sampleRate,
                com.sherpaonnx.audio.pipeline.LiveAppendOrigin.Ingress(
                  com.sherpaonnx.audio.pipeline.LiveAudioIngressSource.FILE_INGEST,
                ),
                backpressure = useBackpressure,
                // A cancel ends a wait behind a reader that stopped (a paused player).
                abortFlagAddr = cancelFlagAddr,
              )
              // What went in before an abort, a finalize or a release counts too.
              status.framesIngested += outcome.written
              if (outcome.result !=
                com.sherpaonnx.audio.pipeline.LiveEntry.AppendResult.APPENDED
              ) {
                cancelFlag.set(true)
              }
            } catch (_: Throwable) {
              // Listener/spool/segmentation hooks must not crash native decode thread / JNI.
              cancelFlag.set(true)
            }
          }
        }

        val progressCallback = object {
          fun onProgress(framesDecoded: Long, totalEstimate: Long, percent: Int, sourceSr: Int, sourceCh: Int) {
            srcSampleRate = sourceSr
            srcChannels = sourceCh
            status.totalFramesEstimate = totalEstimate
            status.percent = percent
            emitDecodeProgress(operationId, framesDecoded, totalEstimate, percent, sourceSr, sourceCh)
          }
        }

        @Suppress("UNCHECKED_CAST")
        val result = nativeDecodeFileStreaming(
          nativePath,
          sourceFd,
          targetRate,
          forceMono,
          8192,
          allowDemuxerAutoProbe,
          cancelFlagAddr,
          chunkCallback,
          progressCallback
        ) as? HashMap<String, Any>

        if (result != null) {
          srcSampleRate = (result["sourceSampleRate"] as? Int) ?: srcSampleRate
          srcChannels = (result["sourceChannels"] as? Int) ?: srcChannels
        }

        if (autoFinalize) {
          liveEntry.finalize_()
        }

        status.isRunning = false
        status.percent = 100

        val doneFrames = status.framesIngested
        val doneRate = srcSampleRate
        val doneChannels = srcChannels
        completion = {
          emitDecodeComplete(
            operationId = operationId,
            success = true,
            totalFramesIngested = doneFrames,
            sourceSampleRate = doneRate,
            sourceChannels = doneChannels,
            autoFinalized = autoFinalize,
          )
        }
      } catch (e: com.sherpaonnx.errors.NativeCodedException) {
        val msg = e.message ?: "Unknown error"
        val code = if (e.code.regionMatches(0, "DECODE_", 0, 7)) e.code else "DECODE_INTERNAL_ERROR"
        status.isRunning = false
        status.error = msg

        completion = {
          emitDecodeComplete(
            operationId = operationId,
            success = false,
            error = msg,
            errorCode = code,
          )
        }
      } catch (e: RuntimeException) {
        val msg = e.message ?: "Unknown error"
        status.isRunning = false
        status.error = msg

        completion = {
          emitDecodeComplete(
            operationId = operationId,
            success = false,
            error = msg,
            errorCode = "DECODE_INTERNAL_ERROR",
          )
        }
      } catch (e: Exception) {
        status.isRunning = false
        status.error = e.message

        val errMsg = e.message
        completion = {
          emitDecodeComplete(
            operationId = operationId,
            success = false,
            error = errMsg,
            errorCode = "DECODE_INTERNAL_ERROR",
          )
        }
      } finally {
        // Each release on its own, so one failing never keeps the ingest slot or the cancel
        // flag: the slot is freed before the completion event goes out.
        try { cancelChecker?.let { stopNativeCancelBridge(it, operationId) } } catch (_: Throwable) {}
        try { if (cancelFlagAddr != 0L) nativeFreeCancelFlag(cancelFlagAddr) } catch (_: Throwable) {}
        decodeCancelFlags.remove(operationId)
        ingestingLiveBuffers.remove(liveBufferId)
        try { readHandle.close() } catch (_: Exception) {}
        try { tempSourceFile?.delete() } catch (_: Exception) {}
      }
      completion?.invoke()
    }
  }

  override fun getFileIngestStatus(ingestId: String, promise: Promise) {
    pruneFinishedIngests()
    val status = fileIngestStatuses[ingestId]
    if (status == null) {
      val resultMap = Arguments.createMap()
      resultMap.putBoolean("isRunning", false)
      resultMap.putDouble("framesIngested", 0.0)
      resultMap.putDouble("totalFramesEstimate", 0.0)
      resultMap.putInt("percent", 0)
      resultMap.putString("error", "Ingest not found: $ingestId")
      promise.resolve(resultMap)
      return
    }
    val resultMap = Arguments.createMap()
    resultMap.putBoolean("isRunning", status.isRunning)
    resultMap.putDouble("framesIngested", status.framesIngested.toDouble())
    resultMap.putDouble("totalFramesEstimate", status.totalFramesEstimate.toDouble())
    resultMap.putInt("percent", status.percent)
    if (status.error != null) resultMap.putString("error", status.error)
    promise.resolve(resultMap)
  }

  override fun cancelDecode(operationId: String, promise: Promise) {
    val flag = decodeCancelFlags[operationId]
    if (flag != null) {
      flag.set(true)
    }
    promise.resolve(null)
  }

  override fun createOfflineAudioBufferFromLive(
    liveBufferId: String,
    options: ReadableMap?,
    promise: Promise,
  ) {
    // A whole-recording copy or resample: off the module thread.
    runOffModuleThread("liveAudioCapture", promise, "AUDIO_INTERNAL_ERROR") {
      try {
        val mode =
          if (options != null && options.hasKey("mode") && !options.isNull("mode")) {
            options.getString("mode") ?: "fullIfSpooled"
          } else {
            "fullIfSpooled"
          }
        val targetSampleRateHz =
          if (
            options != null &&
              options.hasKey("targetSampleRateHz") &&
              !options.isNull("targetSampleRateHz")
          ) {
            options.getDouble("targetSampleRateHz").toInt()
          } else {
            null
          }
        val entry = com.sherpaonnx.audio.pipeline.PipelineAudioRegistry.createOfflineFromLive(
          liveBufferId,
          mode,
          targetSampleRateHz,
        )
        promise.resolve(entry.toWritableMap())
      } catch (e: IllegalArgumentException) {
        promise.reject(com.sherpaonnx.audio.pipeline.PipelineAudioErrorCodes.INVALID_ARGUMENT, e.message, e)
      } catch (e: com.sherpaonnx.audio.pipeline.BufferInvalidatedException) {
        promise.reject(com.sherpaonnx.audio.pipeline.PipelineAudioErrorCodes.BUFFER_INVALIDATED, e.message, e)
      } catch (e: com.sherpaonnx.audio.pipeline.PipelineAudioException) {
        promise.reject(e.code, e.message, e)
      } catch (e: IllegalStateException) {
        promise.reject(com.sherpaonnx.audio.pipeline.PipelineAudioErrorCodes.INVALID_STATE, e.message, e)
      } catch (e: Exception) {
        promise.reject(com.sherpaonnx.audio.pipeline.PipelineAudioErrorCodes.INTERNAL_ERROR, e.message, e)
      }
    }
  }

  override fun createOfflineAudioBufferFromOffline(
    offlineBufferId: String,
    options: ReadableMap?,
    promise: Promise,
  ) {
    // A whole-recording copy or resample: off the module thread.
    runOffModuleThread("audioBufferCopy:$offlineBufferId", promise, "AUDIO_INTERNAL_ERROR") {
      try {
        val targetSampleRateHz =
          if (
            options != null &&
              options.hasKey("targetSampleRateHz") &&
              !options.isNull("targetSampleRateHz")
          ) {
            options.getDouble("targetSampleRateHz").toInt()
          } else {
            null
          }
        val fromUs =
          if (options != null && options.hasKey("fromUs") && !options.isNull("fromUs")) {
            options.getDouble("fromUs")
          } else {
            null
          }
        val toUs =
          if (options != null && options.hasKey("toUs") && !options.isNull("toUs")) {
            options.getDouble("toUs")
          } else {
            null
          }
        val entry = com.sherpaonnx.audio.pipeline.PipelineAudioRegistry.createOfflineFromOffline(
          offlineBufferId,
          targetSampleRateHz,
          fromUs,
          toUs,
        )
        promise.resolve(entry.toWritableMap())
      } catch (e: com.sherpaonnx.audio.pipeline.PipelineAudioException) {
        promise.reject(e.code, e.message, e)
      } catch (e: IllegalArgumentException) {
        val msg = e.message ?: ""
        val code =
          if (msg.contains("not found", ignoreCase = true)) {
            com.sherpaonnx.audio.pipeline.PipelineAudioErrorCodes.BUFFER_NOT_FOUND
          } else {
            com.sherpaonnx.audio.pipeline.PipelineAudioErrorCodes.INVALID_ARGUMENT
          }
        promise.reject(code, e.message, e)
      } catch (e: Exception) {
        promise.reject(com.sherpaonnx.audio.pipeline.PipelineAudioErrorCodes.INTERNAL_ERROR, e.message, e)
      }
    }
  }

  override fun createOfflineAudioBufferFromDifference(
    mixBufferId: String,
    partBufferId: String,
    options: ReadableMap?,
    promise: Promise,
  ) {
    // A whole-recording copy or resample: off the module thread.
    runOffModuleThread("audioBufferCopy:$mixBufferId", promise, "AUDIO_INTERNAL_ERROR") {
      try {
        val gain =
          if (options != null && options.hasKey("gain") && !options.isNull("gain")) {
            options.getDouble("gain").toFloat()
          } else {
            1.0f
          }
        val entry = com.sherpaonnx.audio.pipeline.PipelineAudioRegistry.createOfflineFromDifference(
          mixBufferId,
          partBufferId,
          gain,
        )
        promise.resolve(entry.toWritableMap())
      } catch (e: com.sherpaonnx.audio.pipeline.PipelineAudioException) {
        promise.reject(e.code, e.message, e)
      } catch (e: Exception) {
        promise.reject(com.sherpaonnx.audio.pipeline.PipelineAudioErrorCodes.INTERNAL_ERROR, e.message, e)
      }
    }
  }

  override fun transferOfflineAudioBufferFromLive(liveBufferId: String, mode: String?, promise: Promise) {
    // Stopping the capture waits for the audio thread (up to 2 s) and a transfer copies the
    // whole recording, so these run off the module thread, in call order.
    runOffModuleThread("liveAudioCapture", promise, "AUDIO_INTERNAL_ERROR") {
      try {
        val entry = com.sherpaonnx.audio.pipeline.PipelineAudioRegistry.transferOfflineFromLive(
          liveBufferId,
          mode ?: "fullIfSpooled"
        )
        promise.resolve(entry.toWritableMap())
      } catch (e: com.sherpaonnx.audio.pipeline.TransferException) {
        promise.reject(e.code, e.message, e)
      } catch (e: Exception) {
        promise.reject(com.sherpaonnx.audio.pipeline.PipelineAudioErrorCodes.INTERNAL_ERROR, e.message, e)
      }
    }
  }

  override fun createEmptyOfflineAudioBuffer(sampleRate: Double, channelCount: Double?, promise: Promise) {
    try {
      val entry = com.sherpaonnx.audio.pipeline.PipelineAudioRegistry.createEmptyOffline(
        sampleRate.toInt(),
        channelCount?.toInt() ?: 1
      )
      promise.resolve(entry.toWritableMap())
    } catch (e: IllegalArgumentException) {
      promise.reject(com.sherpaonnx.audio.pipeline.PipelineAudioErrorCodes.INVALID_ARGUMENT, e.message, e)
    } catch (e: Exception) {
      promise.reject(com.sherpaonnx.audio.pipeline.PipelineAudioErrorCodes.INTERNAL_ERROR, e.message, e)
    }
  }

  override fun populateOfflineAudioBufferIfEmpty(
    targetBufferId: String,
    sourceBufferId: String,
    _options: ReadableMap?,
    promise: Promise,
  ) {
    try {
      com.sherpaonnx.audio.pipeline.PipelineAudioRegistry.populateOfflineIfEmpty(
        targetBufferId = targetBufferId,
        sourceBufferId = sourceBufferId,
      )
      promise.resolve(null)
    } catch (e: IllegalStateException) {
      promise.reject(
        com.sherpaonnx.audio.pipeline.PipelineAudioErrorCodes.INVALID_STATE,
        e.message,
        e
      )
    } catch (e: IllegalArgumentException) {
      val msg = e.message ?: ""
      val code = if (
        msg.contains("not found", ignoreCase = true)
      ) {
        com.sherpaonnx.audio.pipeline.PipelineAudioErrorCodes.BUFFER_NOT_FOUND
      } else {
        com.sherpaonnx.audio.pipeline.PipelineAudioErrorCodes.INVALID_ARGUMENT
      }
      promise.reject(code, e.message, e)
    } catch (e: Exception) {
      promise.reject(
        com.sherpaonnx.audio.pipeline.PipelineAudioErrorCodes.INTERNAL_ERROR,
        e.message,
        e
      )
    }
  }

  override fun createEmptyLiveAudioBuffer(options: ReadableMap, promise: Promise) {
    try {
      val sampleRate =
        if (options.hasKey("sampleRate") && !options.isNull("sampleRate")) {
          options.getDouble("sampleRate").toInt()
        } else {
          16000
        }
      val channelCount = if (options.hasKey("channelCount")) options.getDouble("channelCount").toInt() else 1
      // Capacities cross in ms (policy); the ring and the retention are sized in seconds internally.
      val ringSeconds = (if (options.hasKey("ringMs")) options.getDouble("ringMs") else 60_000.0) / 1000.0

      val emitAppendedEvents =
        options.hasKey("emitAppendedEvents") && !options.isNull("emitAppendedEvents") && options.getBoolean("emitAppendedEvents")
      val appendEventMinIntervalMs =
        if (options.hasKey("appendEventMinIntervalMs") && !options.isNull("appendEventMinIntervalMs")) {
          options.getDouble("appendEventMinIntervalMs").toInt().coerceAtLeast(0)
        } else {
          0
        }

      // Parse retention options
      val retentionModeStr = if (options.hasKey("retentionMode") && !options.isNull("retentionMode"))
        options.getString("retentionMode") else "auto"
      val retentionSeconds = (if (options.hasKey("retentionMs") && !options.isNull("retentionMs"))
        options.getDouble("retentionMs") else 0.0) / 1000.0
      val retentionPath = if (options.hasKey("retentionPath") && !options.isNull("retentionPath"))
        options.getString("retentionPath") else null

      val persistence: com.sherpaonnx.audio.pipeline.PersistenceConfig? = when (retentionModeStr) {
        "none" -> null
        "auto" -> {
          // Auto: a session spool in a temporary file the SDK deletes on release.
          val tempDir = reactApplicationContext.cacheDir
          val tempPath = java.io.File(tempDir, "live_spool_${java.util.UUID.randomUUID()}.wav").absolutePath
          com.sherpaonnx.audio.pipeline.PersistenceConfig(
            filePath = tempPath,
            retentionMode = com.sherpaonnx.audio.pipeline.RetentionMode.AUTO,
          )
        }
        "session" -> {
          val path = retentionPath ?: run {
            val tempDir = reactApplicationContext.cacheDir
            java.io.File(tempDir, "live_spool_${java.util.UUID.randomUUID()}.wav").absolutePath
          }
          com.sherpaonnx.audio.pipeline.PersistenceConfig(
            filePath = path,
            retentionMode = com.sherpaonnx.audio.pipeline.RetentionMode.SESSION,
          )
        }
        "maxDuration" -> {
          if (!(retentionSeconds > 0.0 && retentionSeconds.isFinite())) {
            throw IllegalArgumentException("retention mode 'maxDuration' requires a finite maxMs > 0")
          }
          val path = retentionPath ?: run {
            val tempDir = reactApplicationContext.cacheDir
            java.io.File(tempDir, "live_spool_${java.util.UUID.randomUUID()}.wav").absolutePath
          }
          com.sherpaonnx.audio.pipeline.PersistenceConfig(
            filePath = path,
            retentionMode = com.sherpaonnx.audio.pipeline.RetentionMode.MAX_SECONDS,
            retentionSeconds = retentionSeconds,
          )
        }
        "path" -> {
          val path = retentionPath ?: throw IllegalArgumentException("retention mode 'path' requires a retentionPath")
          val trimStr = if (options.hasKey("retentionTrim") && !options.isNull("retentionTrim"))
            options.getString("retentionTrim") else "session"
          val mode = when (trimStr) {
            "auto" -> com.sherpaonnx.audio.pipeline.RetentionMode.AUTO
            "maxDuration" -> com.sherpaonnx.audio.pipeline.RetentionMode.MAX_SECONDS
            "session" -> com.sherpaonnx.audio.pipeline.RetentionMode.SESSION
            else -> throw IllegalArgumentException("Unknown retentionTrim '$trimStr'. Valid values are: 'auto', 'maxDuration', 'session'.")
          }
          val trimMaxSeconds = (if (trimStr == "maxDuration" && options.hasKey("retentionTrimMaxMs") && !options.isNull("retentionTrimMaxMs"))
            options.getDouble("retentionTrimMaxMs") else 0.0) / 1000.0
          if (trimStr == "maxDuration" && !(trimMaxSeconds > 0.0 && trimMaxSeconds.isFinite())) {
            throw IllegalArgumentException("retention.trim 'maxDuration' requires a finite maxMs > 0")
          }
          com.sherpaonnx.audio.pipeline.PersistenceConfig(
            filePath = path,
            retentionMode = mode,
            retentionSeconds = trimMaxSeconds,
          )
        }
        else -> throw IllegalArgumentException("Unknown retentionMode '$retentionModeStr'")
      }

      // Only a spool path the SDK chose is deleted on release; a caller's path is kept
      // ('auto' always uses its own temp file).
      // The orchestration accumulators mark their own path temporary ('retentionTemporary').
      val retentionTemporary = options.hasKey("retentionTemporary") && !options.isNull("retentionTemporary") &&
        options.getBoolean("retentionTemporary")
      val isTemporary = persistence != null &&
        (retentionModeStr == "auto" ||
          (retentionModeStr != "path" && retentionPath == null) ||
          (retentionModeStr == "path" && retentionTemporary))

      val entry = com.sherpaonnx.audio.pipeline.PipelineAudioRegistry.createLive(
        sampleRate = sampleRate,
        channelCount = channelCount,
        windowSeconds = ringSeconds,
        persistence = persistence,
        appendEventConfig = com.sherpaonnx.audio.pipeline.LiveAppendEventConfig(
          enabled = emitAppendedEvents,
          minIntervalMs = appendEventMinIntervalMs,
        ),
        onFramesAppended = { event ->
          emitPipelineLiveAudioChunk(event)
        },
        isTemporarySpool = isTemporary,
      )
      promise.resolve(entry.toWritableMap())
    } catch (e: IllegalArgumentException) {
      promise.reject(com.sherpaonnx.audio.pipeline.PipelineAudioErrorCodes.INVALID_ARGUMENT, e.message, e)
    } catch (e: com.sherpaonnx.audio.pipeline.PipelineAudioException) {
      promise.reject(e.code, e.message, e)
    } catch (e: Exception) {
      promise.reject(com.sherpaonnx.audio.pipeline.PipelineAudioErrorCodes.INTERNAL_ERROR, e.message, e)
    }
  }

  override fun appendOfflineToLiveAudioBuffer(liveBufferId: String, offlineBufferId: String, promise: Promise) {
    // A whole-recording copy or resample: off the module thread.
    runOffModuleThread("liveAudioCapture", promise, "AUDIO_INTERNAL_ERROR") {
      try {
        com.sherpaonnx.audio.pipeline.PipelineAudioRegistry.appendOfflineToLive(liveBufferId, offlineBufferId)
        promise.resolve(null)
      } catch (e: com.sherpaonnx.audio.pipeline.PipelineAudioException) {
        promise.reject(e.code, e.message, e)
      } catch (e: IllegalArgumentException) {
        promise.reject(com.sherpaonnx.audio.pipeline.PipelineAudioErrorCodes.INVALID_ARGUMENT, e.message, e)
      } catch (e: IllegalStateException) {
        promise.reject(com.sherpaonnx.audio.pipeline.PipelineAudioErrorCodes.INVALID_STATE, e.message, e)
      } catch (e: Exception) {
        promise.reject(com.sherpaonnx.audio.pipeline.PipelineAudioErrorCodes.INTERNAL_ERROR, e.message, e)
      }
    }
  }

  override fun finalizeLiveAudioBuffer(liveBufferId: String, promise: Promise) {
    // Stopping the capture waits for the audio thread (up to 2 s) and a transfer copies the
    // whole recording, so these run off the module thread, in call order.
    runOffModuleThread("liveAudioCapture", promise, "AUDIO_INTERNAL_ERROR") {
      try {
        com.sherpaonnx.audio.pipeline.PipelineAudioRegistry.finalizeLive(liveBufferId)
        promise.resolve(null)
      } catch (e: com.sherpaonnx.audio.pipeline.PipelineAudioException) {
        promise.reject(e.code, e.message, e)
      } catch (e: IllegalArgumentException) {
        promise.reject(com.sherpaonnx.audio.pipeline.PipelineAudioErrorCodes.BUFFER_NOT_FOUND, e.message, e)
      } catch (e: IllegalStateException) {
        promise.reject(com.sherpaonnx.audio.pipeline.PipelineAudioErrorCodes.INVALID_STATE, e.message, e)
      } catch (e: Exception) {
        promise.reject(com.sherpaonnx.audio.pipeline.PipelineAudioErrorCodes.INTERNAL_ERROR, e.message, e)
      }
    }
  }

  // Map of operationId → cancel flag for active audio save operations
  private val saveCancelFlags = java.util.concurrent.ConcurrentHashMap<String, java.util.concurrent.atomic.AtomicBoolean>()

  private fun validateAudioSaveParams(format: String, rate: Int, promise: Promise): Boolean {
    val supportedFormats = setOf("wav", "mp3", "flac", "aac", "m4a", "opus", "webm", "mkv", "ogg")
    if (!supportedFormats.contains(format.lowercase())) {
      promise.reject("AUDIO_SAVE_UNSUPPORTED_FORMAT", "Unsupported format: $format")
      return false
    }
    if (rate < 0) {
      promise.reject("AUDIO_SAVE_INVALID_SAMPLE_RATE", "outputSampleRateHz must be >= 0")
      return false
    }
    val fmt = format.lowercase()
    if (fmt == "mp3" && rate != 0 && rate != 32000 && rate != 44100 && rate != 48000) {
      promise.reject("AUDIO_SAVE_INVALID_SAMPLE_RATE", "MP3 output sample rate must be 32000, 44100, 48000, or 0. Received: $rate")
      return false
    }
    if ((fmt == "opus" || fmt == "ogg" || fmt == "webm" || fmt == "mkv") && rate != 0 && rate !in setOf(8000, 12000, 16000, 24000, 48000)) {
      promise.reject("AUDIO_SAVE_INVALID_SAMPLE_RATE", "Opus output sample rate must be 8000, 12000, 16000, 24000, 48000, or 0. Received: $rate")
      return false
    }
    return true
  }

  private data class ResolvedDestination(
    val outputPath: String,
    val outputKind: String,
    val resolvedOutputPath: String,
    val writeHandle: com.sherpaonnx.fileio.FileIOResolver.WriteHandle,
    val tmpFile: File?
  ) {
    /** Immediately before a native writer truncates [outputPath] in place (see FileIOResolver.prepareForOverwrite). */
    fun prepareForOverwrite() {
      (writeHandle as? com.sherpaonnx.fileio.FileIOResolver.WriteHandle.FilePath)?.prepareForOverwrite()
    }
  }

  /**
   * Maps [FileDestination] → native encoder output path. Temp file usage for `saveAudioBufferToFile` /
   * `saveFileAsAudioFile` on Android only:
   *
   * - **fs**, **app**: [FileIOResolver.WriteHandle.FilePath] → encoder writes that path directly (**no** app temp).
   * - **contentUri**: always [WriteHandle.Stream] (`openOutputStream` only; FD+fopen on provider URIs is unreliable)
   *   → encode to `cacheDir/fileio_save_*.<fmt>` then [copyTmpToStreamIfNeeded] (**same** path as contentTree).
   * - **contentTree**: always [WriteHandle.Stream] (SAF tree + `createDocument`) → **always** temp + copy.
   *
   * **Cleanup:** On success or controlled failure, [saveAudioBufferToFile] / [saveFileAsAudioFile] `finally` calls
   * [cleanupSaveDestination] (closes handles, deletes `tmpFile`) and catch blocks call [cleanupOutputFile] on the
   * encoder path when it pointed at a temp file. If the **process dies** (crash, `kill -9`), that code does not run;
   * [fileIOHelper.sweepStaleFileioScratchFiles] is invoked here before each resolve to drop **old** scratch files
   * (default max age 1 hour) so orphans do not accumulate forever.
   */
  private fun resolveDestinationForSave(destination: ReadableMap, fmt: String): ResolvedDestination {
    fileIOHelper.sweepStaleFileioScratchFiles()
    val writeHandle = fileIOHelper.resolveDestination(
      destination = destination,
      overwrite = true,
      // e.g. app base "documents" → files/docs/ — mkdir so fopen in native encoder succeeds
      createParentDirectories = true,
    )

    val outputPath: String
    val outputKind: String
    val resolvedOutputPath: String
    var tmpFile: File? = null

    when (val handle = writeHandle) {
      is com.sherpaonnx.fileio.FileIOResolver.WriteHandle.FilePath -> {
        outputPath = handle.file.absolutePath
        outputKind = "fs"
        resolvedOutputPath = handle.file.absolutePath
      }
      is com.sherpaonnx.fileio.FileIOResolver.WriteHandle.Stream -> {
        val fallbackTmp = File(reactApplicationContext.cacheDir, "fileio_save_${java.util.UUID.randomUUID()}.$fmt")
        tmpFile = fallbackTmp
        outputPath = fallbackTmp.absolutePath
        outputKind = "contentUri"
        resolvedOutputPath = handle.resultUri.toString()
      }
    }

    return ResolvedDestination(outputPath, outputKind, resolvedOutputPath, writeHandle, tmpFile)
  }

  private fun copyTmpToStreamIfNeeded(dest: ResolvedDestination) {
    if (dest.tmpFile != null) {
      val streamHandle = dest.writeHandle as? com.sherpaonnx.fileio.FileIOResolver.WriteHandle.Stream
        ?: throw RuntimeException("Expected stream write handle for temp-file fallback")
      java.io.FileInputStream(dest.tmpFile).use { input ->
        com.sherpaonnx.fileio.FileIOStreamCopy.copy(input, streamHandle.outputStream)
      }
    }
  }

  private fun cleanupSaveDestination(dest: ResolvedDestination?) {
    try { dest?.writeHandle?.close() } catch (_: Exception) {}
    try { dest?.tmpFile?.delete() } catch (_: Exception) {}
  }

  /**
   * What a destination path named before a write: nothing ([existed] false) or the file
   * `(dev, ino)` with its size and modification time (seconds: the nanosecond field needs API 27),
   * so an in-place rewrite shows.
   */
  private data class OutputSnapshot(
    val existed: Boolean,
    val dev: Long,
    val ino: Long,
    val size: Long = 0L,
    val mtimeSec: Long = 0L
  )

  private fun snapshotOutput(path: String?): OutputSnapshot? {
    if (path == null) return null
    return try {
      val st = android.system.Os.stat(path)
      OutputSnapshot(true, st.st_dev, st.st_ino, st.st_size, st.st_mtime)
    } catch (e: android.system.ErrnoException) {
      // Only ENOENT means "absent"; any other errno is unknown (do not delete).
      if (e.errno == android.system.OsConstants.ENOENT) OutputSnapshot(false, 0L, 0L)
      else null
    } catch (_: Exception) {
      null
    }
  }

  /**
   * Deletes [path] after a failed write only when the write produced it: the path named nothing,
   * or a different file, in [before], or the same file with a changed size or modification time
   * (the write truncated or rewrote it). A file that is unchanged (a refused or early-failed
   * write) is the caller's and stays. Does nothing without a snapshot.
   */
  private fun cleanupOutputFile(path: String?, before: OutputSnapshot?) {
    if (path == null || before == null) return
    val now = snapshotOutput(path) ?: return
    if (!now.existed) return
    if (before.existed && before.dev == now.dev && before.ino == now.ino &&
      before.size == now.size && before.mtimeSec == now.mtimeSec
    ) return
    try { File(path).delete() } catch (_: Exception) {}
  }

  /** Save rejection code: a failed write of the output keeps one code on both platforms. */
  private fun saveFailureCode(code: String, message: String?): String =
    when {
      code == com.sherpaonnx.audio.pipeline.PipelineAudioErrorCodes.BUFFER_NOT_FOUND ->
        "AUDIO_SAVE_BUFFER_NOT_FOUND"
      code == com.sherpaonnx.audio.pipeline.PipelineAudioErrorCodes.FILE_WRITE_FAILED ||
        code == com.sherpaonnx.fileio.FileIOErrorCodes.WRITE_FAILED ||
        code == "AUDIO_FILE_WRITE_FAILED" ->
        "AUDIO_SAVE_FILE_WRITE_FAILED"
      else -> code
    }

  private fun audioSavePublicCode(e: com.sherpaonnx.errors.NativeCodedException): String =
    when (e.code) {
      "AUDIO_FILE_WRITE_FAILED" -> "AUDIO_SAVE_FILE_WRITE_FAILED"
      "ENCODE_CANCELLED", "AUDIO_SAVE_CANCELLED" -> "AUDIO_SAVE_CANCELLED"
      "AUDIO_SAVE_ENCODE_FAILED",
      "AUDIO_SAVE_SOURCE_NOT_FOUND",
      "AUDIO_SAVE_FILE_WRITE_FAILED",
      "AUDIO_SAVE_INVALID_RANGE",
      "AUDIO_SAVE_BUFFER_EMPTY",
      "AUDIO_SAVE_BUFFER_NOT_FOUND",
      "AUDIO_SAVE_DESTINATION_INVALID",
      "AUDIO_SAVE_BUFFER_NOT_FINALIZED",
      "AUDIO_SAVE_BUFFER_INVALIDATED" -> e.code
      else -> "AUDIO_SAVE_ENCODE_FAILED"
    }

  private fun sanitizeResolvedOutputPath(dest: ResolvedDestination?): String {
    val resolved = dest?.resolvedOutputPath?.trim().orEmpty()
    if (resolved.isNotEmpty()) return resolved
    val output = dest?.outputPath?.trim().orEmpty()
    if (output.isNotEmpty()) return output
    throw com.sherpaonnx.errors.NativeCodedException("AUDIO_SAVE_DESTINATION_INVALID", "Empty resolved output path")
  }

  private fun sanitizeOutputKind(dest: ResolvedDestination?): String {
    val kind = dest?.outputKind?.trim().orEmpty()
    return if (kind.isNotEmpty()) kind else "fs"
  }

  private fun encodeViaPcm(
    samples: FloatArray, sampleRate: Int, channelCount: Int,
    outputPath: String, format: String, outputSampleRateHz: Int,
    bitrate: Int, quality: Int, operationId: String,
    cancelFlagAddr: Long,
    progress: com.sherpaonnx.audio.AudioSaveProgressReporter? = null,
  ) {
    val sessionPtr = nativeEncodeSessionCreate(
      outputPath, format, sampleRate, channelCount,
      outputSampleRateHz, bitrate, quality,
      samples.size.toLong() / channelCount,
      cancelFlagAddr
    )
    if (sessionPtr == 0L) throw SherpaOnnxModule.encodeSessionCreateFailure()

    try {
      val chunkFrames = 4096
      var offset = 0
      val totalFrames = samples.size / channelCount
      while (offset < totalFrames) {
        val end = minOf(offset + chunkFrames, totalFrames)
        val chunkSampleCount = (end - offset) * channelCount
        val chunk = FloatArray(chunkSampleCount)
        System.arraycopy(samples, offset * channelCount, chunk, 0, chunkSampleCount)
        nativeEncodeSessionFeedChunk(sessionPtr, chunk, end - offset)
        offset = end
        progress?.report(offset.toLong(), totalFrames.toLong())
      }
      nativeEncodeSessionFinish(sessionPtr)
    } finally {
      nativeEncodeSessionRelease(sessionPtr)
    }
  }

  private fun encodeViaOfflineReader(
    entry: com.sherpaonnx.audio.pipeline.OfflineEntry,
    outputPath: String, format: String, outputSampleRateHz: Int,
    bitrate: Int, quality: Int, operationId: String,
    cancelFlagAddr: Long,
    rangesUs: List<com.sherpaonnx.audio.AudioSaveRanges.UsRange> = emptyList(),
    progress: com.sherpaonnx.audio.AudioSaveProgressReporter? = null,
  ) {
    val channelCount = entry.channelCount
    if (channelCount <= 0 || (entry.numSamples % channelCount) != 0) {
      throw com.sherpaonnx.errors.NativeCodedException("AUDIO_SAVE_ENCODE_FAILED", "Invalid channel/sample alignment")
    }
    val totalFrames = (entry.numSamples / channelCount).toLong()
    val spans = if (rangesUs.isEmpty()) {
      listOf(com.sherpaonnx.audio.FrameSpan(0L, totalFrames))
    } else {
      com.sherpaonnx.audio.AudioSaveRanges.toFrameSpans(
        com.sherpaonnx.audio.AudioSaveRanges.normalizeUs(rangesUs),
        entry.sampleRate,
        totalFrames,
      )
    }
    val selectedFrames = com.sherpaonnx.audio.AudioSaveRanges.totalFrames(spans)
    if (selectedFrames <= 0L) {
      throw com.sherpaonnx.errors.NativeCodedException("AUDIO_SAVE_BUFFER_EMPTY", "Buffer is empty")
    }
    val sessionPtr = nativeEncodeSessionCreate(
      outputPath, format, entry.sampleRate, channelCount,
      outputSampleRateHz, bitrate, quality,
      selectedFrames,
      cancelFlagAddr
    )
    if (sessionPtr == 0L) throw SherpaOnnxModule.encodeSessionCreateFailure()

    try {
      val chunkFrames = 4096
      val chunkSamples = chunkFrames * channelCount
      val scratch = FloatArray(chunkSamples)
      var framesFed = 0L
      entry.createReader().use { reader ->
        for (span in spans) {
          val startSample = (span.startFrame * channelCount).toInt()
          reader.seekToSample(startSample)
          var at = span.startFrame
          while (at < span.endFrame) {
            val wantFrames = minOf(chunkFrames.toLong(), span.endFrame - at).toInt()
            val wantSamples = wantFrames * channelCount
            val samplesRead = reader.readSamples(scratch, 0, wantSamples)
            if (samplesRead <= 0) {
              // A read inside the clamped span makes progress; zero would loop forever.
              throw com.sherpaonnx.errors.NativeCodedException("AUDIO_SAVE_ENCODE_FAILED", "Short read at frame $at")
            }
            if ((samplesRead % channelCount) != 0) {
              throw com.sherpaonnx.errors.NativeCodedException("AUDIO_SAVE_ENCODE_FAILED", "Invalid read alignment")
            }
            val framesRead = samplesRead / channelCount
            val chunk = if (samplesRead == scratch.size) scratch else scratch.copyOf(samplesRead)
            nativeEncodeSessionFeedChunk(sessionPtr, chunk, framesRead)
            at += framesRead.toLong()
            framesFed += framesRead.toLong()
            progress?.report(framesFed, selectedFrames)
          }
        }
      }
      nativeEncodeSessionFinish(sessionPtr)
    } finally {
      nativeEncodeSessionRelease(sessionPtr)
    }
  }

  private fun encodeViaDecodeFile(
    inputPath: String?, inputFd: Int, outputPath: String, format: String,
    outputSampleRateHz: Int, bitrate: Int, quality: Int,
    operationId: String, cancelFlagAddr: Long,
    rangesUs: List<com.sherpaonnx.audio.AudioSaveRanges.UsRange> = emptyList(),
    progress: com.sherpaonnx.audio.AudioSaveProgressReporter? = null,
  ) {
    val normalizedRanges = com.sherpaonnx.audio.AudioSaveRanges.normalizeUs(rangesUs)
    if (normalizedRanges.isEmpty()) {
      encodeViaDecodeFileFull(
        inputPath, inputFd, outputPath, format,
        outputSampleRateHz, bitrate, quality, cancelFlagAddr, progress,
      )
      return
    }
    encodeViaDecodeFileRanges(
      inputPath, inputFd, outputPath, format,
      outputSampleRateHz, bitrate, quality, cancelFlagAddr, normalizedRanges, progress,
    )
  }

  /** Full-file batch decode → encode (existing behavior). */
  private fun encodeViaDecodeFileFull(
    inputPath: String?, inputFd: Int, outputPath: String, format: String,
    outputSampleRateHz: Int, bitrate: Int, quality: Int,
    cancelFlagAddr: Long,
    progress: com.sherpaonnx.audio.AudioSaveProgressReporter? = null,
  ) {
    var encodeSessionPtr = 0L
    try {
      val batchResult = nativeDecodeFileToBuffer(
        inputPath,
        inputFd,
        0,
        true,
        8192,
        cancelFlagAddr
      ) as? HashMap<String, Any> ?: throw com.sherpaonnx.errors.NativeCodedException("AUDIO_SAVE_SOURCE_NOT_FOUND", "Decode failed")

      val samples = batchResult["samples"] as? FloatArray ?: FloatArray(0)
      val srcRate = (batchResult["sourceSampleRate"] as? Int) ?: 16000
      if (samples.isEmpty()) throw com.sherpaonnx.errors.NativeCodedException("AUDIO_SAVE_SOURCE_NOT_FOUND", "Decoded file is empty")

      encodeSessionPtr = nativeEncodeSessionCreate(
        outputPath, format, srcRate, 1,
        outputSampleRateHz, bitrate, quality,
        samples.size.toLong(),
        cancelFlagAddr
      )
      if (encodeSessionPtr == 0L) throw SherpaOnnxModule.encodeSessionCreateFailure()

      val chunkFrames = 4096
      var offset = 0
      while (offset < samples.size) {
        val end = minOf(offset + chunkFrames, samples.size)
        val chunk = FloatArray(end - offset)
        System.arraycopy(samples, offset, chunk, 0, end - offset)
        nativeEncodeSessionFeedChunk(encodeSessionPtr, chunk, end - offset)
        offset = end
        progress?.report(offset.toLong(), samples.size.toLong())
      }
      nativeEncodeSessionFinish(encodeSessionPtr)
    } finally {
      if (encodeSessionPtr != 0L) nativeEncodeSessionRelease(encodeSessionPtr)
    }
  }

  /**
   * Single streaming decode pass; only feed frames inside selected ms ranges.
   * Uses decoded PCM clock (absolute frame index), not container timestamps alone.
   */
  private fun encodeViaDecodeFileRanges(
    inputPath: String?, inputFd: Int, outputPath: String, format: String,
    outputSampleRateHz: Int, bitrate: Int, quality: Int,
    cancelFlagAddr: Long,
    rangesUs: List<com.sherpaonnx.audio.AudioSaveRanges.UsRange>,
    progress: com.sherpaonnx.audio.AudioSaveProgressReporter? = null,
  ) {
    var encodeSessionPtr = 0L
    var srcRate = 0
    var absoluteFrame = 0L
    var spans: List<com.sherpaonnx.audio.FrameSpan> = emptyList()
    var selectedFramesEstimate = 0L
    var fedFrames = 0L
    val pending = ArrayList<Pair<FloatArray, Int>>(2)

    fun ensureSpans(rate: Int, totalEstimate: Long) {
      if (srcRate > 0) return
      srcRate = rate
      val totalFrames = if (totalEstimate > 0L) totalEstimate else Long.MAX_VALUE / 4
      spans = com.sherpaonnx.audio.AudioSaveRanges.toFrameSpans(rangesUs, srcRate, totalFrames)
      selectedFramesEstimate = com.sherpaonnx.audio.AudioSaveRanges.totalFrames(spans)
      if (selectedFramesEstimate <= 0L) {
        throw com.sherpaonnx.errors.NativeCodedException("AUDIO_SAVE_BUFFER_EMPTY", "Buffer is empty")
      }
    }

    fun ensureSession() {
      if (encodeSessionPtr != 0L) return
      if (srcRate <= 0 || selectedFramesEstimate <= 0L) return
      encodeSessionPtr = nativeEncodeSessionCreate(
        outputPath, format, srcRate, 1,
        outputSampleRateHz, bitrate, quality,
        selectedFramesEstimate,
        cancelFlagAddr
      )
      if (encodeSessionPtr == 0L) {
        throw SherpaOnnxModule.encodeSessionCreateFailure()
      }
    }

    fun feedInRange(samples: FloatArray, frameCount: Int) {
      if (frameCount <= 0) return
      val chunkStart = absoluteFrame
      val chunkEnd = absoluteFrame + frameCount
      for (span in spans) {
        if (span.endFrame <= chunkStart) continue
        if (span.startFrame >= chunkEnd) break
        val from = maxOf(span.startFrame, chunkStart)
        val to = minOf(span.endFrame, chunkEnd)
        val take = (to - from).toInt()
        if (take <= 0) continue
        ensureSession()
        val localStart = (from - chunkStart).toInt()
        val chunk =
          if (localStart == 0 && take == frameCount) samples
          else samples.copyOfRange(localStart, localStart + take)
        nativeEncodeSessionFeedChunk(encodeSessionPtr, chunk, take)
        fedFrames += take.toLong()
        progress?.report(fedFrames, selectedFramesEstimate)
      }
      absoluteFrame = chunkEnd
    }

    try {
      @Suppress("UNCHECKED_CAST")
      val decodeResult = nativeDecodeFileStreaming(
        inputPath,
        inputFd,
        0,
        true,
        8192,
        true,
        cancelFlagAddr,
        object {
          fun onChunk(samples: FloatArray, frameCount: Int) {
            if (srcRate <= 0) {
              pending.add(samples.copyOf(frameCount) to frameCount)
              return
            }
            feedInRange(samples, frameCount)
          }
        },
        object {
          fun onProgress(
            framesDecoded: Long,
            totalEstimate: Long,
            percent: Int,
            sourceSr: Int,
            sourceCh: Int,
          ) {
            if (sourceSr > 0 && srcRate <= 0) {
              ensureSpans(sourceSr, totalEstimate)
              for ((buf, n) in pending) {
                feedInRange(buf, n)
              }
              pending.clear()
            }
          }
        }
      ) as? HashMap<String, Any>
        ?: throw com.sherpaonnx.errors.NativeCodedException("AUDIO_SAVE_SOURCE_NOT_FOUND", "Null result from native decode")

      val resultRate = (decodeResult["sourceSampleRate"] as? Int) ?: 0
      val totalDecoded = (decodeResult["totalFramesDecoded"] as? Long) ?: absoluteFrame
      if (srcRate <= 0 && resultRate > 0) {
        ensureSpans(resultRate, totalDecoded)
        for ((buf, n) in pending) {
          feedInRange(buf, n)
        }
        pending.clear()
      } else if (pending.isNotEmpty() && srcRate > 0) {
        for ((buf, n) in pending) {
          feedInRange(buf, n)
        }
        pending.clear()
      }

      if (fedFrames <= 0L) {
        throw com.sherpaonnx.errors.NativeCodedException("AUDIO_SAVE_BUFFER_EMPTY", "Buffer is empty")
      }
      if (encodeSessionPtr == 0L) {
        throw com.sherpaonnx.errors.NativeCodedException("AUDIO_SAVE_ENCODE_FAILED", "Encode session was not created")
      }
      nativeEncodeSessionFinish(encodeSessionPtr)
    } finally {
      if (encodeSessionPtr != 0L) nativeEncodeSessionRelease(encodeSessionPtr)
    }
  }

  override fun saveAudioBufferToFile(
    bufferId: String,
    destination: ReadableMap,
    format: String,
    outputSampleRateHz: Double,
    bitrate: Double,
    quality: Double,
    operationId: String,
    ranges: ReadableArray?,
    promise: Promise
  ) {
    val rate = outputSampleRateHz.toInt()
    if (!validateAudioSaveParams(format, rate, promise)) return

    val rangesUs = try {
      com.sherpaonnx.audio.AudioSaveRanges.parseUsRanges(ranges)
    } catch (e: com.sherpaonnx.errors.NativeCodedException) {
      promise.reject("AUDIO_SAVE_INVALID_RANGE", e.message, e)
      return
    } catch (e: IllegalArgumentException) {
      promise.reject("AUDIO_SAVE_INVALID_RANGE", e.message, e)
      return
    }

    val fmt = format.lowercase()
    val cancelFlag = java.util.concurrent.atomic.AtomicBoolean(false)
    saveCancelFlags[operationId] = cancelFlag

    decodeExecutor.execute {
      var dest: ResolvedDestination? = null
      // Null until the encoder is about to open the output: a request that fails its checks
      // must leave a file that is already at the destination alone. Afterwards it records what
      // the destination named, so a failure removes only a file this save created or replaced.
      var before: OutputSnapshot? = null
      try {
        dest = resolveDestinationForSave(destination, fmt)

        // Allocate native cancel flag
        val cancelFlagAddr = nativeAllocateCancelFlag()
        if (cancelFlag.get()) {
          nativeFreeCancelFlag(cancelFlagAddr)
          throw com.sherpaonnx.errors.NativeCodedException("AUDIO_SAVE_CANCELLED", "Operation cancelled")
        }
        val cancelChecker = startNativeCancelBridge(cancelFlag, cancelFlagAddr, operationId)
        val progress = newAudioSaveProgressReporter(operationId)

        try {
          if (bufferId.startsWith("off_")) {
            saveOfflineBuffer(
              bufferId, dest.outputPath, fmt, rate, bitrate.toInt(), quality.toInt(),
              operationId, cancelFlagAddr, rangesUs, progress,
              onOutputOpening = { before = snapshotOutput(dest?.outputPath) },
            )
          } else if (bufferId.startsWith("live_")) {
            saveLiveBuffer(
              bufferId, dest.outputPath, fmt, rate, bitrate.toInt(), quality.toInt(),
              operationId, cancelFlagAddr, rangesUs, progress,
              onOutputOpening = { before = snapshotOutput(dest?.outputPath) },
            )
          } else {
            throw com.sherpaonnx.errors.NativeCodedException("AUDIO_SAVE_SOURCE_NOT_FOUND", "Invalid buffer ID prefix: expected off_ or live_")
          }
        } finally {
          stopNativeCancelBridge(cancelChecker, operationId)
          nativeFreeCancelFlag(cancelFlagAddr)
        }

        copyTmpToStreamIfNeeded(dest)
        // Final 100 % event, sent on this thread before the promise resolves.
        progress.complete()

        val result = com.facebook.react.bridge.Arguments.createMap().apply {
          putString("outputKind", sanitizeOutputKind(dest))
          putString("outputPath", sanitizeResolvedOutputPath(dest))
        }
        promise.resolve(result)
      } catch (e: com.sherpaonnx.fileio.FileIOException) {
        cleanupOutputFile(dest?.outputPath, before)
        promise.reject(saveFailureCode(e.code, e.message), e.message, e)
      } catch (e: com.sherpaonnx.audio.pipeline.PipelineAudioException) {
        cleanupOutputFile(dest?.outputPath, before)
        promise.reject(saveFailureCode(e.code, e.message), e.message, e)
      } catch (e: IllegalArgumentException) {
        cleanupOutputFile(dest?.outputPath, before)
        promise.reject("AUDIO_SAVE_SOURCE_NOT_FOUND", e.message, e)
      } catch (e: IllegalStateException) {
        cleanupOutputFile(dest?.outputPath, before)
        promise.reject("AUDIO_SAVE_ENCODE_FAILED", e.message, e)
      } catch (e: com.sherpaonnx.errors.NativeCodedException) {
        cleanupOutputFile(dest?.outputPath, before)
        promise.reject(audioSavePublicCode(e), e.message, e)
      } catch (e: RuntimeException) {
        cleanupOutputFile(dest?.outputPath, before)
        promise.reject("AUDIO_SAVE_ENCODE_FAILED", e.message, e)
      } catch (e: Exception) {
        cleanupOutputFile(dest?.outputPath, before)
        promise.reject("AUDIO_SAVE_ENCODE_FAILED", e.message, e)
      } finally {
        saveCancelFlags.remove(operationId)
        cleanupSaveDestination(dest)
      }
    }
  }

  private fun saveOfflineBuffer(
    bufferId: String, outputPath: String, format: String, rate: Int,
    bitrate: Int, quality: Int, operationId: String, cancelFlagAddr: Long,
    rangesUs: List<com.sherpaonnx.audio.AudioSaveRanges.UsRange> = emptyList(),
    progress: com.sherpaonnx.audio.AudioSaveProgressReporter? = null,
    onOutputOpening: () -> Unit = {},
  ) {
    val entry = com.sherpaonnx.audio.pipeline.PipelineAudioRegistry.getOffline(bufferId)
      ?: throw com.sherpaonnx.errors.NativeCodedException("AUDIO_SAVE_BUFFER_NOT_FOUND", "Offline buffer not found: $bufferId")
    if (entry.numSamples == 0) throw com.sherpaonnx.errors.NativeCodedException("AUDIO_SAVE_BUFFER_EMPTY", "Buffer is empty")
    if (entry.sourceModified) {
      throw com.sherpaonnx.audio.pipeline.PipelineAudioException(
        com.sherpaonnx.audio.pipeline.PipelineAudioErrorCodes.BUFFER_SOURCE_MODIFIED,
        "The file this audio buffer maps was changed after the buffer was created",
      )
    }

    onOutputOpening()
    encodeViaOfflineReader(
      entry, outputPath, format, rate, bitrate, quality, operationId, cancelFlagAddr, rangesUs,
      progress,
    )
  }

  private fun saveLiveBuffer(
    bufferId: String, outputPath: String, format: String, rate: Int,
    bitrate: Int, quality: Int, operationId: String, cancelFlagAddr: Long,
    rangesUs: List<com.sherpaonnx.audio.AudioSaveRanges.UsRange> = emptyList(),
    progress: com.sherpaonnx.audio.AudioSaveProgressReporter? = null,
    onOutputOpening: () -> Unit = {},
  ) {
    val entry = com.sherpaonnx.audio.pipeline.PipelineAudioRegistry.getLive(bufferId)
      ?: if (com.sherpaonnx.audio.pipeline.PipelineAudioRegistry.isInvalidatedLiveBuffer(bufferId)) {
        throw com.sherpaonnx.errors.NativeCodedException("AUDIO_SAVE_BUFFER_INVALIDATED", "Live audio buffer $bufferId was moved into an offline buffer and is no longer valid")
      } else {
        throw com.sherpaonnx.errors.NativeCodedException("AUDIO_SAVE_BUFFER_NOT_FOUND", "Live buffer not found: $bufferId")
      }
    if (entry.state != com.sherpaonnx.audio.pipeline.LiveEntry.State.FINISHED)
      throw com.sherpaonnx.errors.NativeCodedException("AUDIO_SAVE_BUFFER_NOT_FINALIZED", "Live buffer must be finalized before conversion")
    if (entry.numSamples == 0L) throw com.sherpaonnx.errors.NativeCodedException("AUDIO_SAVE_BUFFER_EMPTY", "Buffer is empty")
    if (entry.hasActiveSpool && entry.spoolFailed) {
      // The file lacks the end of the recording, and the ring only holds its last window.
      throw com.sherpaonnx.audio.pipeline.PipelineAudioException(
        com.sherpaonnx.audio.pipeline.PipelineAudioErrorCodes.TRANSFER_SPOOL_UNAVAILABLE,
        "A write to the recording's spool file failed, so the file does not hold the whole recording",
      )
    }

    onOutputOpening()
    val spoolPath = entry.spoolFilePath
    if (spoolPath != null) {
      encodeViaDecodeFile(
        spoolPath, -1, outputPath, format, rate, bitrate, quality, operationId, cancelFlagAddr, rangesUs,
        progress,
      )
    } else if (rangesUs.isEmpty()) {
      val snapshot = entry.snapshotRing()
      encodeViaPcm(
        snapshot, entry.sampleRate, 1, outputPath, format, rate, bitrate, quality, operationId,
        cancelFlagAddr, progress,
      )
    } else {
      // Ring snapshot + ranges: slice selected frames from PCM (mono).
      val snapshot = entry.snapshotRing()
      val totalFrames = snapshot.size.toLong()
      val spans = com.sherpaonnx.audio.AudioSaveRanges.toFrameSpans(
        com.sherpaonnx.audio.AudioSaveRanges.normalizeUs(rangesUs),
        entry.sampleRate,
        totalFrames,
      )
      val selected = com.sherpaonnx.audio.AudioSaveRanges.totalFrames(spans)
      if (selected <= 0L) throw com.sherpaonnx.errors.NativeCodedException("AUDIO_SAVE_BUFFER_EMPTY", "Buffer is empty")
      val merged = FloatArray(selected.toInt())
      var out = 0
      for (span in spans) {
        val n = (span.endFrame - span.startFrame).toInt()
        System.arraycopy(snapshot, span.startFrame.toInt(), merged, out, n)
        out += n
      }
      encodeViaPcm(
        merged, entry.sampleRate, 1, outputPath, format, rate, bitrate, quality, operationId,
        cancelFlagAddr, progress,
      )
    }
  }

  override fun saveFileAsAudioFile(
    source: ReadableMap,
    destination: ReadableMap,
    format: String,
    outputSampleRateHz: Double,
    bitrate: Double,
    quality: Double,
    operationId: String,
    ranges: ReadableArray?,
    promise: Promise
  ) {
    val rate = outputSampleRateHz.toInt()
    if (!validateAudioSaveParams(format, rate, promise)) return

    val rangesUs = try {
      com.sherpaonnx.audio.AudioSaveRanges.parseUsRanges(ranges)
    } catch (e: com.sherpaonnx.errors.NativeCodedException) {
      promise.reject("AUDIO_SAVE_INVALID_RANGE", e.message, e)
      return
    } catch (e: IllegalArgumentException) {
      promise.reject("AUDIO_SAVE_INVALID_RANGE", e.message, e)
      return
    }

    val fmt = format.lowercase()
    val cancelFlag = java.util.concurrent.atomic.AtomicBoolean(false)
    saveCancelFlags[operationId] = cancelFlag

    decodeExecutor.execute {
      var readHandle: com.sherpaonnx.fileio.FileIOResolver.ReadHandle? = null
      var dest: ResolvedDestination? = null
      // Null until the encoder is about to open the output (see saveAudioBufferToFile).
      var before: OutputSnapshot? = null

      try {
        val resolvedHandle = fileIOHelper.resolveSource(source)
        readHandle = resolvedHandle
        val source = when (resolvedHandle) {
          is com.sherpaonnx.fileio.FileIOResolver.ReadHandle.FilePath -> {
            resolvedHandle.file.absolutePath to -1
          }
          is com.sherpaonnx.fileio.FileIOResolver.ReadHandle.FileDescriptor -> {
            null to resolvedHandle.pfd.fd
          }
          is com.sherpaonnx.fileio.FileIOResolver.ReadHandle.Stream -> {
            throw FileIOException(
              FileIOErrorCodes.UNSUPPORTED_ON_PLATFORM,
              "DECODE_UNSUPPORTED_SOURCE: Non-seekable stream source is not supported; provide a seekable fd/path"
            )
          }
        }
        val sourcePath = source.first
        val sourceFd = source.second

        dest = resolveDestinationForSave(destination, fmt)

        val cancelFlagAddr = nativeAllocateCancelFlag()
        if (cancelFlag.get()) {
          nativeFreeCancelFlag(cancelFlagAddr)
          throw com.sherpaonnx.errors.NativeCodedException("AUDIO_SAVE_CANCELLED", "Operation cancelled")
        }
        val cancelChecker = startNativeCancelBridge(cancelFlag, cancelFlagAddr, operationId)
        val progress = newAudioSaveProgressReporter(operationId)

        try {
          before = snapshotOutput(dest.outputPath)
          encodeViaDecodeFile(
            sourcePath, sourceFd, dest.outputPath, fmt, rate, bitrate.toInt(), quality.toInt(),
            operationId, cancelFlagAddr, rangesUs, progress,
          )
        } finally {
          stopNativeCancelBridge(cancelChecker, operationId)
          nativeFreeCancelFlag(cancelFlagAddr)
        }

        copyTmpToStreamIfNeeded(dest)
        // Final 100 % event, sent on this thread before the promise resolves.
        progress.complete()

        val result = com.facebook.react.bridge.Arguments.createMap().apply {
          putString("outputKind", sanitizeOutputKind(dest))
          putString("outputPath", sanitizeResolvedOutputPath(dest))
        }
        promise.resolve(result)
      } catch (e: com.sherpaonnx.fileio.FileIOException) {
        cleanupOutputFile(dest?.outputPath, before)
        promise.reject(saveFailureCode(e.code, e.message), e.message, e)
      } catch (e: IllegalArgumentException) {
        cleanupOutputFile(dest?.outputPath, before)
        promise.reject("AUDIO_SAVE_ENCODE_FAILED", e.message, e)
      } catch (e: com.sherpaonnx.errors.NativeCodedException) {
        cleanupOutputFile(dest?.outputPath, before)
        promise.reject(audioSavePublicCode(e), e.message, e)
      } catch (e: RuntimeException) {
        cleanupOutputFile(dest?.outputPath, before)
        promise.reject("AUDIO_SAVE_ENCODE_FAILED", e.message, e)
      } catch (e: Exception) {
        cleanupOutputFile(dest?.outputPath, before)
        promise.reject("AUDIO_SAVE_ENCODE_FAILED", e.message, e)
      } finally {
        saveCancelFlags.remove(operationId)
        try { readHandle?.close() } catch (_: Exception) {}
        cleanupSaveDestination(dest)
      }
    }
  }

  override fun cancelAudioSave(operationId: String, promise: Promise) {
    val flag = saveCancelFlags.remove(operationId)
    if (flag != null) {
      flag.set(true)
    }
    promise.resolve(null)
  }

  override fun getPipelineAudioBufferInfo(bufferId: String, promise: Promise) {
    try {
      val info = com.sherpaonnx.audio.pipeline.PipelineAudioRegistry.getInfo(bufferId)
      promise.resolve(info)
    } catch (e: IllegalArgumentException) {
      promise.reject(com.sherpaonnx.audio.pipeline.PipelineAudioErrorCodes.BUFFER_NOT_FOUND, e.message, e)
    } catch (e: IllegalStateException) {
      promise.reject(com.sherpaonnx.audio.pipeline.PipelineAudioErrorCodes.BUFFER_INVALIDATED, e.message, e)
    } catch (e: Exception) {
      promise.reject(com.sherpaonnx.audio.pipeline.PipelineAudioErrorCodes.INTERNAL_ERROR, e.message, e)
    }
  }

  override fun releasePipelineAudioBuffer(bufferId: String, promise: Promise) {
    com.sherpaonnx.audio.pipeline.PipelineAudioRegistry.release(bufferId)
    promise.resolve(null)
  }

  override fun startMicToLiveAudioBuffer(liveBufferId: String, promise: Promise) {
    // Stopping the capture waits for the audio thread (up to 2 s) and a transfer copies the
    // whole recording, so these run off the module thread, in call order.
    runOffModuleThread("liveAudioCapture", promise, "AUDIO_CAPTURE_FAILED") {
      try {
        // Stop any existing mic sink
        micToLiveSink?.stop()
        micToLiveSink = null

        val liveEntry = com.sherpaonnx.audio.pipeline.PipelineAudioRegistry.getLive(liveBufferId)
          ?: if (com.sherpaonnx.audio.pipeline.PipelineAudioRegistry.isInvalidatedLiveBuffer(liveBufferId)) {
            throw com.sherpaonnx.audio.pipeline.PipelineAudioException(
              com.sherpaonnx.audio.pipeline.PipelineAudioErrorCodes.BUFFER_INVALIDATED,
              "Live audio buffer $liveBufferId was moved into an offline buffer and is no longer valid",
            )
          } else {
            throw com.sherpaonnx.audio.pipeline.PipelineAudioException(
              com.sherpaonnx.audio.pipeline.PipelineAudioErrorCodes.BUFFER_NOT_FOUND,
              "Live buffer not found: $liveBufferId",
            )
          }

        if (liveEntry.state != com.sherpaonnx.audio.pipeline.LiveEntry.State.RECORDING) {
          throw com.sherpaonnx.audio.pipeline.PipelineAudioException(
            com.sherpaonnx.audio.pipeline.PipelineAudioErrorCodes.BUFFER_NOT_RECORDING,
            "Live buffer is finalized, cannot capture into it",
          )
        }

        val sink = com.sherpaonnx.audio.pipeline.MicToLiveBufferSink(
          context = reactApplicationContext,
          liveEntry = liveEntry,
          listener = object : com.sherpaonnx.audio.pipeline.MicCaptureListener {
            override fun onInputChanged(input: com.sherpaonnx.audio.pipeline.MicInputInfo?, reason: String) {
              val payload = Arguments.createMap()
              payload.putString("type", "inputChanged")
              payload.putString("liveBufferId", liveBufferId)
              payload.putString("reason", reason)
              if (input != null) {
                val inputMap = Arguments.createMap()
                inputMap.putString("id", input.id)
                inputMap.putString("name", input.name)
                inputMap.putString("kind", input.kind)
                payload.putMap("input", inputMap)
              }
              emitDeviceEvent("pipelineLiveMicEvent", payload)
            }

            override fun onPaused(reason: String) {
              val payload = Arguments.createMap()
              payload.putString("type", "paused")
              payload.putString("liveBufferId", liveBufferId)
              payload.putString("reason", reason)
              emitDeviceEvent("pipelineLiveMicEvent", payload)
            }

            override fun onResumed() {
              val payload = Arguments.createMap()
              payload.putString("type", "resumed")
              payload.putString("liveBufferId", liveBufferId)
              emitDeviceEvent("pipelineLiveMicEvent", payload)
            }

            override fun onInterruptionEnded(shouldResume: Boolean) {
              val payload = Arguments.createMap()
              payload.putString("type", "interruptionEnded")
              payload.putString("liveBufferId", liveBufferId)
              payload.putBoolean("shouldResume", shouldResume)
              emitDeviceEvent("pipelineLiveMicEvent", payload)
            }

            override fun onError(code: String, message: String) {
              val payload = Arguments.createMap()
              payload.putString("code", code)
              payload.putString("message", message)
              payload.putString("liveBufferId", liveBufferId)
              emitDeviceEvent("pipelineLiveAudioError", payload)
            }
          },
          logTag = NAME
        )
        micToLiveSink = sink
        sink.start()
        promise.resolve(null)
      } catch (e: com.sherpaonnx.audio.pipeline.MicCaptureException) {
        micToLiveSink = null
        promise.reject(com.sherpaonnx.audio.pipeline.PipelineAudioErrorCodes.CAPTURE_FAILED, e.message, e)
      } catch (e: com.sherpaonnx.audio.pipeline.PipelineAudioException) {
        promise.reject(e.code, e.message, e)
      } catch (e: IllegalArgumentException) {
        promise.reject(com.sherpaonnx.audio.pipeline.PipelineAudioErrorCodes.INVALID_ARGUMENT, e.message, e)
      } catch (e: IllegalStateException) {
        promise.reject(com.sherpaonnx.audio.pipeline.PipelineAudioErrorCodes.INVALID_STATE, e.message, e)
      } catch (e: Exception) {
        promise.reject(com.sherpaonnx.audio.pipeline.PipelineAudioErrorCodes.CAPTURE_FAILED, e.message, e)
      }
    }
  }

  override fun pauseMicToLiveAudioBuffer(promise: Promise) {
    runOffModuleThread("liveAudioCapture", promise, "AUDIO_CAPTURE_FAILED") {
      val sink = micToLiveSink
      if (sink == null || !sink.isRunning) {
        promise.reject(
          com.sherpaonnx.audio.pipeline.PipelineAudioErrorCodes.INVALID_STATE,
          "No microphone capture to pause"
        )
        return@runOffModuleThread
      }
      sink.pause()
      promise.resolve(null)
    }
  }

  override fun getMicCaptureState(promise: Promise) {
    val sink = micToLiveSink
    val map = Arguments.createMap()
    if (sink == null || !sink.isRunning) {
      map.putString("state", "idle")
      map.putNull("pauseReason")
      map.putNull("liveBufferId")
    } else {
      val reason = sink.currentPauseReason
      map.putString("state", if (reason == null) "recording" else "paused")
      if (reason == null) map.putNull("pauseReason") else map.putString("pauseReason", reason)
      map.putString("liveBufferId", sink.liveBufferId)
    }
    promise.resolve(map)
  }

  override fun resumeMicToLiveAudioBuffer(promise: Promise) {
    runOffModuleThread("liveAudioCapture", promise, "AUDIO_CAPTURE_FAILED") {
      val sink = micToLiveSink
      if (sink == null || !sink.isRunning) {
        promise.reject(
          com.sherpaonnx.audio.pipeline.PipelineAudioErrorCodes.INVALID_STATE,
          "No microphone capture to resume"
        )
        return@runOffModuleThread
      }
      if (sink.currentPauseReason != null) {
        // A released or moved buffer answers its not-found / invalidated code; only a buffer
        // that is still registered but finalized is not recording.
        val live = com.sherpaonnx.audio.pipeline.PipelineAudioRegistry.getLive(sink.liveBufferId)
        if (live == null) {
          if (com.sherpaonnx.audio.pipeline.PipelineAudioRegistry.isInvalidatedLiveBuffer(sink.liveBufferId)) {
            promise.reject(
              com.sherpaonnx.audio.pipeline.PipelineAudioErrorCodes.BUFFER_INVALIDATED,
              "Live audio buffer ${sink.liveBufferId} was moved into an offline buffer and is no longer valid"
            )
          } else {
            promise.reject(
              com.sherpaonnx.audio.pipeline.PipelineAudioErrorCodes.BUFFER_NOT_FOUND,
              "Live buffer not found: ${sink.liveBufferId}"
            )
          }
          return@runOffModuleThread
        }
        if (live.state != com.sherpaonnx.audio.pipeline.LiveEntry.State.RECORDING) {
          promise.reject(
            com.sherpaonnx.audio.pipeline.PipelineAudioErrorCodes.BUFFER_NOT_RECORDING,
            "Live buffer is finalized, cannot resume capture into it"
          )
          return@runOffModuleThread
        }
      }
      try {
        sink.resume()
        promise.resolve(null)
      } catch (e: com.sherpaonnx.audio.pipeline.MicCaptureException) {
        promise.reject(com.sherpaonnx.audio.pipeline.PipelineAudioErrorCodes.CAPTURE_FAILED, e.message, e)
      }
    }
  }

  override fun stopMicToLiveAudioBuffer(promise: Promise) {
    // Stopping the capture waits for the audio thread (up to 2 s) and a transfer copies the
    // whole recording, so these run off the module thread, in call order.
    runOffModuleThread("liveAudioCapture", promise, "AUDIO_CAPTURE_FAILED") {
      try {
        micToLiveSink?.stop()
        micToLiveSink = null
        promise.resolve(null)
      } catch (e: Exception) {
        promise.reject(com.sherpaonnx.audio.pipeline.PipelineAudioErrorCodes.CAPTURE_FAILED, e.message, e)
      }
    }
  }

  override fun listAvailableInputDevices(promise: Promise) {
    try {
      val listed = com.sherpaonnx.audio.session.PaAudioSessionCoordinator.listRecordableInputs(reactApplicationContext)

      val routedInputId = micToLiveSink?.currentRoutedDeviceId()
      val defaultInputId = listed.firstOrNull { it.type == AudioDeviceInfo.TYPE_BUILTIN_MIC }?.id
        ?: listed.firstOrNull()?.id
      val selectedInputId = routedInputId ?: defaultInputId

      val out = Arguments.createArray()
      for (device in listed) {
        val map = Arguments.createMap()
        map.putString("id", device.id.toString())
        map.putString("name", device.name)
        map.putString("kind", normalizeInputDeviceKind(device.type))
        map.putBoolean("selected", selectedInputId != null && device.id == selectedInputId)
        map.putBoolean("default", device.id == defaultInputId)
        map.putBoolean("canSelect", Build.VERSION.SDK_INT >= Build.VERSION_CODES.M)
        out.pushMap(map)
      }

      promise.resolve(out)
    } catch (e: Exception) {
      promise.reject(com.sherpaonnx.audio.pipeline.PipelineAudioErrorCodes.CAPTURE_FAILED, e.message, e)
    }
  }

  // ==================== Pipeline Text Buffers ====================

  override fun createEmptyOfflineTextBuffer(promise: Promise) {
    try {
      val entry = com.sherpaonnx.text.pipeline.TextPipelineRegistry.createEmptyOffline()
      promise.resolve(entry.toWritableMap())
    } catch (e: Exception) {
      promise.reject(com.sherpaonnx.text.pipeline.TextErrorCodes.INTERNAL_ERROR, e.message, e)
    }
  }

  override fun createOfflineTextBufferFromLive(liveBufferId: String, mode: String?, promise: Promise) {
    try {
      val entry = com.sherpaonnx.text.pipeline.TextPipelineRegistry.createOfflineFromLive(liveBufferId, mode ?: "fullIfSpooled")
      promise.resolve(entry.toWritableMap())
    } catch (e: com.sherpaonnx.text.pipeline.TextPipelineException) {
      promise.reject(e.code, e.message, e)
    } catch (e: Exception) {
      promise.reject(com.sherpaonnx.text.pipeline.TextErrorCodes.INTERNAL_ERROR, e.message, e)
    }
  }

  override fun createOfflineTextBufferFromText(text: String, options: ReadableMap?, promise: Promise) {
    try {
      val lang = options?.getString("lang") ?: ""
      val emotion = options?.getString("emotion") ?: ""
      val event = options?.getString("event") ?: ""
      val entry = com.sherpaonnx.text.pipeline.TextPipelineRegistry.createOfflineFromText(text, lang, emotion, event)
      promise.resolve(entry.toWritableMap())
    } catch (e: Exception) {
      promise.reject(com.sherpaonnx.text.pipeline.TextErrorCodes.INTERNAL_ERROR, e.message, e)
    }
  }

  /** Optional string list in populate options (e.g. STT tokens); empty when absent. */
  private fun readPopulateStringArray(options: ReadableMap?, key: String): Array<String> {
    if (options == null || !options.hasKey(key) || options.isNull(key)) return emptyArray()
    val arr = options.getArray(key) ?: return emptyArray()
    return Array(arr.size()) { i -> if (arr.isNull(i)) "" else arr.getString(i) ?: "" }
  }

  /** Optional µs list in populate options (STT token times); empty when absent. */
  private fun readPopulateUsArray(options: ReadableMap?, key: String): LongArray {
    if (options == null || !options.hasKey(key) || options.isNull(key)) return longArrayOf()
    val arr = options.getArray(key) ?: return longArrayOf()
    return LongArray(arr.size()) { i -> if (arr.isNull(i)) 0L else Math.round(arr.getDouble(i)) }
  }

  override fun populateOfflineTextBufferIfEmpty(
    bufferId: String,
    text: String,
    options: ReadableMap?,
    promise: Promise,
  ) {
    try {
      val entry = com.sherpaonnx.text.pipeline.TextPipelineRegistry.getOffline(bufferId)
      if (entry == null) {
        promise.reject(
          com.sherpaonnx.text.pipeline.TextErrorCodes.BUFFER_NOT_FOUND,
          "Offline text buffer not found: $bufferId"
        )
        return
      }
      entry.populate(
        text = text,
        tokens = readPopulateStringArray(options, "tokens"),
        timestampsUs = readPopulateUsArray(options, "timestampsUs"),
        durationsUs = readPopulateUsArray(options, "durationsUs"),
        lang = options?.getString("lang") ?: "",
        emotion = options?.getString("emotion") ?: "",
        event = options?.getString("event") ?: "",
      )
      promise.resolve(null)
    } catch (e: IllegalStateException) {
      promise.reject(com.sherpaonnx.text.pipeline.TextErrorCodes.ALREADY_POPULATED, e.message, e)
    } catch (e: Exception) {
      promise.reject(com.sherpaonnx.text.pipeline.TextErrorCodes.INTERNAL_ERROR, e.message, e)
    }
  }

  override fun createLiveTextBuffer(options: ReadableMap, promise: Promise) {
    try {
      val windowMaxChars = if (options.hasKey("windowMaxChars")) options.getDouble("windowMaxChars").toInt() else 65536
      val maxSegments = if (options.hasKey("maxSegments")) options.getDouble("maxSegments").toInt() else 4096
      val emitPartialEvents = if (options.hasKey("emitPartialEvents")) options.getBoolean("emitPartialEvents") else false
      val partialEventMinIntervalMs = if (options.hasKey("partialEventMinIntervalMs")) options.getDouble("partialEventMinIntervalMs").toLong() else 0L
      // Checked by the native create (TEXT_INVALID_ARGUMENT for an unknown mode).
      val spoolingMode = if (options.hasKey("spoolingMode") && !options.isNull("spoolingMode")) {
        options.getString("spoolingMode")
      } else {
        null
      }
      val spoolingPath = if (options.hasKey("spoolingPath") && !options.isNull("spoolingPath")) {
        options.getString("spoolingPath")
      } else {
        null
      }
      val spoolingTemporary = if (options.hasKey("spoolingTemporary") && !options.isNull("spoolingTemporary")) {
        options.getBoolean("spoolingTemporary")
      } else {
        null
      }
      val spoolingThresholdBytes = if (options.hasKey("spoolingThresholdBytes") && !options.isNull("spoolingThresholdBytes")) {
        options.getDouble("spoolingThresholdBytes").toLong()
      } else {
        0L
      }
      val entry = com.sherpaonnx.text.pipeline.TextPipelineRegistry.createLive(
        windowMaxChars = windowMaxChars,
        maxSegments = maxSegments,
        emitPartialEvents = emitPartialEvents,
        partialEventMinIntervalMs = partialEventMinIntervalMs,
        spoolingModeRaw = spoolingMode,
        spoolingPath = spoolingPath,
        spoolingTemporary = spoolingTemporary,
        spoolingThresholdBytes = spoolingThresholdBytes,
      )
      // Match iOS: native commitSegment (STT/SLID/workers) must notify JS.
      entry.addCommitListener { segment ->
        emitLiveTextSegment(
          liveBufferId = entry.bufferId,
          segment = segment,
          totalSegments = entry.segmentCount,
        )
      }
      promise.resolve(entry.toWritableMap())
    } catch (e: com.sherpaonnx.text.pipeline.TextPipelineException) {
      promise.reject(e.code, e.message, e)
    } catch (e: Exception) {
      promise.reject(com.sherpaonnx.text.pipeline.TextErrorCodes.INTERNAL_ERROR, e.message, e)
    }
  }

  override fun createLiveTextBufferFromOffline(offlineBufferId: String, promise: Promise) {
    try {
      val entry = com.sherpaonnx.text.pipeline.TextPipelineRegistry.createLiveFromOffline(offlineBufferId)
      entry.addCommitListener { segment ->
        emitLiveTextSegment(
          liveBufferId = entry.bufferId,
          segment = segment,
          totalSegments = entry.segmentCount,
        )
      }
      promise.resolve(entry.toWritableMap())
    } catch (e: com.sherpaonnx.text.pipeline.TextPipelineException) {
      promise.reject(e.code, e.message, e)
    } catch (e: Exception) {
      promise.reject(com.sherpaonnx.text.pipeline.TextErrorCodes.INTERNAL_ERROR, e.message, e)
    }
  }

  override fun finalizeLiveTextBuffer(liveBufferId: String, promise: Promise) {
    try {
      val entry = com.sherpaonnx.text.pipeline.TextPipelineRegistry.getLive(liveBufferId)
      if (entry == null) {
        promise.reject(com.sherpaonnx.text.pipeline.TextErrorCodes.BUFFER_NOT_FOUND, "Live text buffer not found: $liveBufferId")
        return
      }
      entry.finalize_()
      promise.resolve(null)
    } catch (e: com.sherpaonnx.text.pipeline.TextPipelineException) {
      promise.reject(e.code, e.message, e)
    } catch (e: Exception) {
      promise.reject(com.sherpaonnx.text.pipeline.TextErrorCodes.INTERNAL_ERROR, e.message, e)
    }
  }

  override fun getPipelineTextBufferInfo(bufferId: String, promise: Promise) {
    try {
      val offline = com.sherpaonnx.text.pipeline.TextPipelineRegistry.getOffline(bufferId)
      if (offline != null) {
        promise.resolve(offline.toWritableMap())
        return
      }
      val live = com.sherpaonnx.text.pipeline.TextPipelineRegistry.getLive(bufferId)
      if (live != null) {
        promise.resolve(live.toWritableMap())
        return
      }
      promise.reject(com.sherpaonnx.text.pipeline.TextErrorCodes.BUFFER_NOT_FOUND, "Text buffer not found: $bufferId")
    } catch (e: Exception) {
      promise.reject(com.sherpaonnx.text.pipeline.TextErrorCodes.INTERNAL_ERROR, e.message, e)
    }
  }

  override fun releasePipelineTextBuffer(bufferId: String, promise: Promise) {
    try {
      com.sherpaonnx.text.pipeline.TextPipelineRegistry.release(bufferId)
      promise.resolve(null)
    } catch (e: Exception) {
      promise.reject(com.sherpaonnx.text.pipeline.TextErrorCodes.INTERNAL_ERROR, e.message, e)
    }
  }

  // ==================== Offline ImageBuffer ====================

  private fun imageInfoToWritableMap(info: Map<String, Any>): com.facebook.react.bridge.WritableMap {
    val m = Arguments.createMap()
    m.putString("bufferId", info["bufferId"] as? String ?: "")
    m.putString("kind", info["kind"] as? String ?: "offlineImageBuffer")
    m.putString("state", info["state"] as? String ?: "immutable")
    when (val fc = info["frameCount"]) {
      is Number -> m.putInt("frameCount", fc.toInt())
      else -> m.putInt("frameCount", 0)
    }
    when (val tb = info["totalBytes"]) {
      is Number -> m.putDouble("totalBytes", tb.toDouble())
      else -> m.putDouble("totalBytes", 0.0)
    }
    m.putString("storageKind", info["storageKind"] as? String ?: "ram")
    when (val tw = info["totalFramesWritten"]) {
      is Number -> m.putDouble("totalFramesWritten", tw.toDouble())
    }
    when (val ev = info["ringEvictedFrames"]) {
      is Number -> m.putDouble("ringEvictedFrames", ev.toDouble())
    }
    when (val spool = info["hasActiveSpool"]) {
      is Boolean -> m.putBoolean("hasActiveSpool", spool)
    }
    return m
  }

  private fun videoInfoToWritableMap(info: Map<String, Any>?): com.facebook.react.bridge.WritableMap {
    requireNotNull(info) { "native video call returned no info" }
    val m = Arguments.createMap()
    for ((k, v) in info) {
      when (v) {
        is String -> m.putString(k, v)
        is Int -> m.putInt(k, v)
        is Long -> m.putDouble(k, v.toDouble())
        is Double -> m.putDouble(k, v)
        is Float -> m.putDouble(k, v.toDouble())
        is Boolean -> m.putBoolean(k, v)
        else -> m.putString(k, v.toString())
      }
    }
    return m
  }

  private fun emitImageProgress(operationId: String?, done: Int, total: Int, phase: String) {
    if (operationId.isNullOrEmpty()) return
    try {
      val event = Arguments.createMap()
      event.putString("operationId", operationId)
      event.putInt("done", done)
      event.putInt("total", total)
      event.putString("phase", phase)
      reactApplicationContext
        .getJSModule(DeviceEventManagerModule.RCTDeviceEventEmitter::class.java)
        .emit("SherpaOnnxImageProgress", event)
    } catch (_: Exception) {
    }
  }

  private fun emitOcrProgress(
    operationId: String?,
    done: Int,
    total: Int,
    phase: String,
    frameIndex: Int,
    frameCount: Int,
  ) {
    if (operationId.isNullOrEmpty()) return
    try {
      val event = Arguments.createMap()
      event.putString("operationId", operationId)
      event.putInt("done", done)
      event.putInt("total", total)
      event.putString("phase", phase)
      event.putInt("frameIndex", frameIndex)
      event.putInt("frameCount", frameCount)
      reactApplicationContext
        .getJSModule(DeviceEventManagerModule.RCTDeviceEventEmitter::class.java)
        .emit("SherpaOnnxOcrProgress", event)
    } catch (_: Exception) {
    }
  }

  override fun detectOcrModel(
    modelDir: String,
    modelType: String?,
    quantization: String?,
    promise: Promise,
  ) {
    runDetect(promise, "OCR_DETECT_FAILED") {
      ocrHelper.detectOcrModel(modelDir, modelType, quantization, promise)
    }
  }

  override fun initializeOcr(instanceId: String, options: ReadableMap, promise: Promise) {
    runOffModuleInit("ocr:$instanceId", promise, "OCR_INIT_FAILED") { initPromise ->
      ocrHelper.initializeOcr(instanceId, options, initPromise)
    }
  }

  override fun ocrRecognize(
    instanceId: String,
    imageBufferId: String,
    textOutBufferId: String,
    options: ReadableMap?,
    promise: Promise,
  ) {
    runOffModuleThread("ocr:$instanceId", promise, "OCR_RECOGNIZE_FAILED") {
      ocrHelper.ocrRecognize(instanceId, imageBufferId, textOutBufferId, options, promise)
    }
  }

  override fun cancelOcrRecognize(operationId: String, promise: Promise) {
    ocrHelper.cancelOcrRecognize(operationId, promise)
  }

  override fun destroyOcr(instanceId: String, promise: Promise) {
    runOffModuleThread("ocr:$instanceId", promise, "OCR_DESTROY_FAILED") {
      ocrHelper.destroyOcr(instanceId, promise)
    }
  }

  override fun isPdfiumEnabled(promise: Promise) {
    pdfHelper.isPdfiumEnabled(promise)
  }

  override fun extractPdfTextLayer(
    source: ReadableMap,
    textOutBufferId: String,
    options: ReadableMap?,
    promise: Promise,
  ) {
    pdfHelper.extractPdfTextLayer(source, textOutBufferId, options, promise)
  }

  override fun rasterizePdfPages(
    source: ReadableMap,
    options: ReadableMap?,
    promise: Promise,
  ) {
    pdfHelper.rasterizePdfPages(source, options, promise)
  }

  override fun extractDocumentText(
    source: ReadableMap,
    textOutBufferId: String,
    options: ReadableMap?,
    promise: Promise,
  ) {
    documentHelper.extractDocumentText(source, textOutBufferId, options, promise)
  }

  override fun extractDocumentImages(
    source: ReadableMap,
    options: ReadableMap?,
    promise: Promise,
  ) {
    documentHelper.extractDocumentImages(source, options, promise)
  }

  override fun detectDocumentFormat(source: ReadableMap, promise: Promise) {
    runDetect(promise, "DOCUMENT_DETECT_FAILED") {
      documentHelper.detectDocumentFormat(source, promise)
    }
  }

  // ========== Reader ==========

  override fun computeFileSourceSha256(source: ReadableMap, promise: Promise) =
    readerHelper.computeFileSourceSha256(source, promise)

  override fun createReaderDocument(
    textBufferId: String,
    imageBufferId: String,
    documentKey: String,
    promise: Promise,
  ) = readerHelper.createReaderDocument(textBufferId, imageBufferId, documentKey, promise)

  override fun createReaderPagesDocument(
    imageBufferId: String,
    documentKey: String,
    promise: Promise,
  ) = readerHelper.createReaderPagesDocument(imageBufferId, documentKey, promise)

  override fun attachReaderPageText(
    documentId: String,
    textBufferId: String,
    promise: Promise,
  ) = readerHelper.attachReaderPageText(documentId, textBufferId, promise)

  override fun getReaderPages(documentId: String, promise: Promise) =
    readerHelper.getReaderPages(documentId, promise)

  override fun insertReaderSection(
    documentId: String,
    after: String,
    sectionId: String,
    title: String,
    keys: ReadableArray,
    types: ReadableArray,
    texts: ReadableArray,
    levels: ReadableArray,
    promise: Promise,
  ) = readerHelper.insertReaderSection(documentId, after, sectionId, title, keys, types, texts, levels, promise)

  override fun removeReaderSection(documentId: String, sectionId: String, promise: Promise) =
    readerHelper.removeReaderSection(documentId, sectionId, promise)

  override fun getReaderBlocks(
    documentId: String,
    start: Double,
    maxCount: Double,
    includeText: Boolean,
    promise: Promise,
  ) = readerHelper.getReaderBlocks(documentId, start, maxCount, includeText, promise)

  override fun findReaderBlockByHash(
    documentId: String,
    textHash: String,
    hintBlockId: String,
    promise: Promise,
  ) = readerHelper.findReaderBlockByHash(documentId, textHash, hintBlockId, promise)

  override fun mapReaderTextRanges(
    documentId: String,
    utf16Starts: ReadableArray,
    utf16Ends: ReadableArray,
    sliceBufferId: String,
    promise: Promise,
  ) = readerHelper.mapReaderTextRanges(documentId, utf16Starts, utf16Ends, sliceBufferId, promise)

  override fun createReaderTextSlice(
    documentId: String,
    fromBlockId: String,
    fromOffset: Double,
    toBlockId: String,
    maxLength: Double,
    promise: Promise,
  ) = readerHelper.createReaderTextSlice(
    documentId,
    fromBlockId,
    fromOffset.toInt(),
    toBlockId,
    maxLength.toInt(),
    promise,
  )

  override fun getReaderToc(documentId: String, promise: Promise) =
    readerHelper.getReaderToc(documentId, promise)

  override fun getReaderSentences(documentId: String, blockIds: ReadableArray, promise: Promise) =
    readerHelper.getReaderSentences(documentId, blockIds, promise)

  override fun saveReaderRecognition(
    documentId: String,
    destination: ReadableMap,
    modelId: String,
    overwrite: Boolean,
    createParentDirectories: Boolean,
    promise: Promise,
  ) = readerHelper.saveReaderRecognition(
    documentId,
    destination,
    modelId,
    overwrite,
    createParentDirectories,
    promise,
  )

  override fun loadReaderRecognition(
    documentId: String,
    source: ReadableMap,
    modelId: String,
    promise: Promise,
  ) = readerHelper.loadReaderRecognition(documentId, source, modelId, promise)

  override fun releaseReaderDocument(documentId: String, promise: Promise) =
    readerHelper.releaseReaderDocument(documentId, promise)

  override fun createEmptyLiveImageBuffer(options: ReadableMap?, promise: Promise) {
    try {
      com.sherpaonnx.image.ImageBufferService.ensureInitialized(reactApplicationContext)
      val ring = if (options != null && options.hasKey("ringFrames")) options.getInt("ringFrames") else 16
      val retention = options?.getString("retention") ?: "session"
      val session = retention != "none"
      val info = com.sherpaonnx.image.ImageBufferService.createLive(ring, session)
      promise.resolve(imageInfoToWritableMap(info))
    } catch (e: com.sherpaonnx.errors.NativeCodedException) {
      val code = if (e.code.regionMatches(0, "IMAGE_", 0, 6)) e.code else "IMAGE_INTERNAL_ERROR"
      promise.reject(code, e.message, e)
    } catch (e: Exception) {
      promise.reject("IMAGE_INTERNAL_ERROR", e.message ?: "createEmptyLiveImageBuffer failed", e)
    }
  }

  override fun appendLiveImageFrame(bufferId: String, base64Bytes: String, promise: Promise) {
    liveImageExecutor.execute { appendLiveImageFrameOnWorker(bufferId, base64Bytes, promise) }
  }

  private fun appendLiveImageFrameOnWorker(bufferId: String, base64Bytes: String, promise: Promise) {
    try {
      com.sherpaonnx.image.ImageBufferService.ensureInitialized(reactApplicationContext)
      val bytes = android.util.Base64.decode(base64Bytes, android.util.Base64.DEFAULT)
      val before = com.sherpaonnx.image.ImageBufferService.getInfo(bufferId)
      com.sherpaonnx.image.ImageBufferService.appendLive(bufferId, bytes)
      val info = com.sherpaonnx.image.ImageBufferService.getInfo(bufferId)
        ?: throw com.sherpaonnx.errors.NativeCodedException("IMAGE_BUFFER_NOT_FOUND", "$bufferId")
      emitLiveImageAppendEvents(bufferId, before, info)
      promise.resolve(imageInfoToWritableMap(info))
    } catch (e: com.sherpaonnx.errors.NativeCodedException) {
      val code = if (e.code.regionMatches(0, "IMAGE_", 0, 6)) e.code else "IMAGE_INTERNAL_ERROR"
      promise.reject(code, e.message, e)
    } catch (e: Exception) {
      promise.reject("IMAGE_INTERNAL_ERROR", e.message ?: "appendLiveImageFrame failed", e)
    }
  }

  override fun ingestFileToLiveImageBuffer(
    source: ReadableMap,
    bufferId: String,
    promise: Promise,
  ) {
    // Reads the whole file (a content:// stream can be slow): off the module
    // queue, so other calls answer meanwhile; in order with append / finalize.
    liveImageExecutor.execute { ingestFileToLiveImageBufferOnWorker(source, bufferId, promise) }
  }

  private fun ingestFileToLiveImageBufferOnWorker(
    source: ReadableMap,
    bufferId: String,
    promise: Promise,
  ) {
    try {
      com.sherpaonnx.image.ImageBufferService.ensureInitialized(reactApplicationContext)
      val handle = fileIOHelper.resolveSource(source)
      val bytes = try {
        readImageSourceBytes(handle)
      } finally {
        try {
          handle.close()
        } catch (_: Exception) {
        }
      }
      val before = com.sherpaonnx.image.ImageBufferService.getInfo(bufferId)
      com.sherpaonnx.image.ImageBufferService.appendLive(bufferId, bytes)
      val info = com.sherpaonnx.image.ImageBufferService.getInfo(bufferId)
        ?: throw com.sherpaonnx.errors.NativeCodedException("IMAGE_BUFFER_NOT_FOUND", "$bufferId")
      emitLiveImageAppendEvents(bufferId, before, info)
      promise.resolve(imageInfoToWritableMap(info))
    } catch (e: com.sherpaonnx.fileio.FileIOException) {
      promise.reject(e.code, e.message, e)
    } catch (e: com.sherpaonnx.errors.NativeCodedException) {
      val code = if (e.code.regionMatches(0, "IMAGE_", 0, 6)) e.code else "IMAGE_INTERNAL_ERROR"
      promise.reject(code, e.message, e)
    } catch (e: Exception) {
      promise.reject("IMAGE_INTERNAL_ERROR", e.message ?: "ingestFileToLiveImageBuffer failed", e)
    }
  }

  override fun finalizeLiveImageBuffer(bufferId: String, promise: Promise) {
    // After the appends and ingests called before it.
    liveImageExecutor.execute { finalizeLiveImageBufferOnWorker(bufferId, promise) }
  }

  private fun finalizeLiveImageBufferOnWorker(bufferId: String, promise: Promise) {
    try {
      com.sherpaonnx.image.ImageBufferService.ensureInitialized(reactApplicationContext)
      val info = com.sherpaonnx.image.ImageBufferService.finishLive(bufferId)
      emitImageLiveEvent("finished", bufferId, info)
      promise.resolve(imageInfoToWritableMap(info))
    } catch (e: com.sherpaonnx.errors.NativeCodedException) {
      val code = if (e.code.regionMatches(0, "IMAGE_", 0, 6)) e.code else "IMAGE_INVALID_STATE"
      promise.reject(code, e.message, e)
    } catch (e: Exception) {
      promise.reject("IMAGE_INVALID_STATE", e.message ?: "finalizeLiveImageBuffer failed", e)
    }
  }

  private fun emitLiveImageAppendEvents(
    bufferId: String,
    before: Map<String, Any>?,
    after: Map<String, Any>,
  ) {
    val evictedBefore = (before?.get("ringEvictedFrames") as? Number)?.toLong() ?: 0L
    val evictedAfter = (after["ringEvictedFrames"] as? Number)?.toLong() ?: 0L
    if (evictedAfter > evictedBefore) {
      emitImageLiveEvent("overflow", bufferId, after)
    }
    emitImageLiveEvent("framesAppended", bufferId, after)
  }

  private fun emitImageLiveEvent(type: String, bufferId: String, info: Map<String, Any>) {
    val body = Arguments.createMap()
    body.putString("type", type)
    body.putString("liveBufferId", bufferId)
    when (val fc = info["frameCount"]) {
      is Number -> body.putInt("frameCount", fc.toInt())
    }
    when (val tw = info["totalFramesWritten"]) {
      is Number -> body.putDouble("totalFramesWritten", tw.toDouble())
    }
    try {
      reactApplicationContext
        .getJSModule(DeviceEventManagerModule.RCTDeviceEventEmitter::class.java)
        .emit("SherpaOnnxImageLiveEvent", body)
    } catch (_: Exception) {
    }
  }

  override fun createEmptyOfflineImageBuffer(promise: Promise) {
    try {
      com.sherpaonnx.image.ImageBufferService.ensureInitialized(reactApplicationContext)
      val info = com.sherpaonnx.image.ImageBufferService.createEmpty()
      promise.resolve(imageInfoToWritableMap(info))
    } catch (e: Exception) {
      promise.reject("IMAGE_INTERNAL_ERROR", e.message, e)
    }
  }

  override fun probeVideoFileDuration(source: ReadableMap, promise: Promise) {
    probeVideoFileNative(source, promise, durationOnly = true)
  }

  override fun probeVideoFileContainer(source: ReadableMap, promise: Promise) {
    probeVideoFileNative(source, promise, durationOnly = false)
  }

  private fun probeVideoFileNative(
    source: ReadableMap,
    promise: Promise,
    durationOnly: Boolean,
  ) {
    decodeExecutor.execute {
      var demux: com.sherpaonnx.fileio.DemuxableOpenedSource? = null
      try {
        com.sherpaonnx.video.VideoBufferService.ensureInitialized(reactApplicationContext)
        demux = fileIOHelper.resolveDemuxableSource(source)
        @Suppress("UNCHECKED_CAST")
        val raw = com.sherpaonnx.video.VideoBufferService.probeVideoFile(demux.path)
          as? HashMap<String, Any>
        if (raw == null) {
          promise.reject("VIDEO_INTERNAL_ERROR", "null video probe result")
          return@execute
        }
        val err = raw["errorCode"] as? String
        if (!err.isNullOrEmpty()) {
          promise.reject(err, raw["errorMessage"] as? String ?: err)
          return@execute
        }
        val map = Arguments.createMap()
        if (durationOnly) {
          val durationUs = (raw["durationUs"] as? Number)?.toDouble() ?: -1.0
          map.putDouble("durationUs", durationUs)
          map.putBoolean("isExact", ((raw["isExact"] as? Number)?.toLong() ?: 0L) != 0L)
        } else {
          map.putString("inputFormatName", raw["inputFormatName"] as? String ?: "")
          map.putString("codecName", raw["codecName"] as? String ?: "")
          map.putInt("codedWidth", (raw["codedWidth"] as? Number)?.toInt() ?: 0)
          map.putInt("codedHeight", (raw["codedHeight"] as? Number)?.toInt() ?: 0)
          val audio = raw["audioCodecName"] as? String
          if (!audio.isNullOrBlank()) {
            map.putString("audioCodecName", audio)
          }
          map.putInt("displayWidth", (raw["displayWidth"] as? Number)?.toInt() ?: 0)
          map.putInt("displayHeight", (raw["displayHeight"] as? Number)?.toInt() ?: 0)
          map.putInt("rotation", (raw["rotation"] as? Number)?.toInt() ?: 0)
          map.putMap(
            "color",
            Arguments.createMap().apply {
              putInt("primaries", (raw["colorPrimaries"] as? Number)?.toInt() ?: 2)
              putInt("transfer", (raw["colorTransfer"] as? Number)?.toInt() ?: 2)
              putInt("matrix", (raw["colorMatrix"] as? Number)?.toInt() ?: 2)
              putInt("range", (raw["colorRange"] as? Number)?.toInt() ?: 0)
            },
          )
          // E25: curve, bit depth, Dolby Vision, HDR metadata (one JSON from C++).
          (raw["colorJson"] as? String)?.let { map.putString("colorJson", it) }
        }
        promise.resolve(map)
      } catch (e: com.sherpaonnx.fileio.FileIOException) {
        android.util.Log.w("SherpaOnnx:video", "probeVideoFile fileio: ${e.message}")
        promise.reject(e.code, e.message, e)
      } catch (e: Exception) {
        promise.reject("VIDEO_INTERNAL_ERROR", e.message, e)
      } finally {
        try {
          demux?.close()
        } catch (_: Exception) {
        }
      }
    }
  }

  override fun createOfflineVideoBufferFromFile(
    source: ReadableMap,
    options: ReadableMap?,
    promise: Promise,
  ) {
    // The open reads the whole file's packet index: off the module queue, so
    // other calls (and previews) are not held while a long file is indexed.
    val decodePolicy =
      if (options != null && options.hasKey("decodePolicy") && !options.isNull("decodePolicy")) {
        options.getString("decodePolicy")
      } else {
        null
      }
    decodeExecutor.execute {
      createOfflineVideoBufferFromFileOnWorker(source, decodePolicy, promise)
    }
  }

  private fun createOfflineVideoBufferFromFileOnWorker(
    source: ReadableMap,
    decodePolicy: String?,
    promise: Promise,
  ) {
    var demux: com.sherpaonnx.fileio.DemuxableOpenedSource? = null
    try {
      com.sherpaonnx.video.VideoBufferService.ensureInitialized(reactApplicationContext)
      demux = fileIOHelper.resolveDemuxableSource(source)
      val info = com.sherpaonnx.video.VideoBufferService.createOfflineFromFile(
        demux.path,
        decodePolicy,
      )
      val bufferId = info?.get("bufferId") as? String
      val err = info?.get("errorCode") as? String
      if (err.isNullOrEmpty() &&
        !bufferId.isNullOrEmpty() &&
        fileIOHelper.isNofdCachePath(demux.path)
      ) {
        videoNofdPins.put(bufferId, demux)?.close()
        demux = null
      }
      if (info == null) {
        android.util.Log.w("SherpaOnnx:video", "createOfflineFromFile null info")
        promise.reject("VIDEO_INTERNAL_ERROR", "native video call returned no info")
      } else {
        promise.resolve(videoInfoToWritableMap(info))
      }
    } catch (e: com.sherpaonnx.fileio.FileIOException) {
      android.util.Log.w("SherpaOnnx:video", "createOfflineFromFile fileio: ${e.message}")
      promise.reject(e.code, e.message, e)
    } catch (e: Exception) {
      android.util.Log.w("SherpaOnnx:video", "createOfflineFromFile fail: ${e.message}")
      promise.reject("VIDEO_INTERNAL_ERROR", e.message, e)
    } finally {
      try {
        demux?.close()
      } catch (_: Exception) {
      }
    }
  }

  override fun createEmptyLiveVideoBuffer(options: ReadableMap?, promise: Promise) {
    try {
      com.sherpaonnx.video.VideoBufferService.ensureInitialized(reactApplicationContext)
      val ring = if (options != null && options.hasKey("ringMs")) options.getDouble("ringMs").toLong() else 10_000L
      val retention = if (options != null && options.hasKey("retentionMode")) options.getInt("retentionMode") else 0
      val retMs =
        if (options != null && options.hasKey("retentionMs") && !options.isNull("retentionMs")) {
          options.getDouble("retentionMs")
        } else {
          0.0
        }
      val retPath = if (options != null && options.hasKey("retentionPath")) options.getString("retentionPath") else null
      val decodePolicy =
        if (options != null && options.hasKey("decodePolicy") && !options.isNull("decodePolicy")) {
          options.getString("decodePolicy")
        } else {
          null
        }
      val info =
        com.sherpaonnx.video.VideoBufferService.createLive(ring, retention, retMs, retPath, decodePolicy)
      val err = info?.get("errorCode") as? String
      if (!err.isNullOrEmpty()) {
        promise.reject(err, info?.get("errorMessage") as? String ?: err)
      } else {
        promise.resolve(videoInfoToWritableMap(info))
      }
    } catch (e: Exception) {
      promise.reject("VIDEO_INTERNAL_ERROR", e.message, e)
    }
  }

  override fun ingestFileToLiveVideoBuffer(
    liveBufferId: String,
    source: ReadableMap,
    options: ReadableMap?,
    promise: Promise,
  ) {
    val realtime = options != null && options.hasKey("pacing") && options.getString("pacing") == "realtime"
    val includeAudio = options == null || !options.hasKey("includeAudio") || options.getBoolean("includeAudio")
    // A realtime ingest takes as long as the clip: it runs on its own worker
    // and resolves when it is done (or stopped by finalize / release), so the
    // module queue (getVideoBufferInfo, createVideoPreviewPlayer, finalize)
    // stays free meanwhile.
    decodeExecutor.execute {
      ingestFileToLiveVideoBufferOnWorker(liveBufferId, source, realtime, includeAudio, promise)
    }
  }

  private fun ingestFileToLiveVideoBufferOnWorker(
    liveBufferId: String,
    source: ReadableMap,
    realtime: Boolean,
    includeAudio: Boolean,
    promise: Promise,
  ) {
    var demux: com.sherpaonnx.fileio.DemuxableOpenedSource? = null
    try {
      com.sherpaonnx.video.VideoBufferService.ensureInitialized(reactApplicationContext)
      demux = fileIOHelper.resolveDemuxableSource(source)
      android.util.Log.i(
        "SherpaOnnx:video",
        "ingestFile live=$liveBufferId kind=${source.getString("kind")} path=${demux.path} realtime=$realtime includeAudio=$includeAudio",
      )
      promise.resolve(
        videoInfoToWritableMap(
          com.sherpaonnx.video.VideoBufferService.ingestFile(
            liveBufferId,
            demux.path,
            realtime,
            includeAudio,
          ),
        ),
      )
    } catch (e: com.sherpaonnx.fileio.FileIOException) {
      android.util.Log.w("SherpaOnnx:video", "ingestFile fileio: ${e.message}")
      promise.reject(e.code, e.message, e)
    } catch (e: Exception) {
      promise.reject("VIDEO_INTERNAL_ERROR", e.message, e)
    } finally {
      try {
        demux?.close()
      } catch (_: Exception) {
      }
    }
  }

  override fun finalizeLiveVideoBuffer(liveBufferId: String, promise: Promise) {
    try {
      com.sherpaonnx.video.VideoBufferService.ensureInitialized(reactApplicationContext)
      promise.resolve(videoInfoToWritableMap(com.sherpaonnx.video.VideoBufferService.finalizeLive(liveBufferId)))
    } catch (e: Exception) {
      promise.reject("VIDEO_INTERNAL_ERROR", e.message, e)
    }
  }

  override fun getVideoBufferInfo(bufferId: String, promise: Promise) {
    try {
      com.sherpaonnx.video.VideoBufferService.ensureInitialized(reactApplicationContext)
      promise.resolve(videoInfoToWritableMap(com.sherpaonnx.video.VideoBufferService.getInfo(bufferId)))
    } catch (e: Exception) {
      promise.reject("VIDEO_INTERNAL_ERROR", e.message, e)
    }
  }

  override fun getVideoKeyframeTimes(bufferId: String, fromUs: Double, toUs: Double, maxCount: Double, promise: Promise) {
    try {
      com.sherpaonnx.video.VideoBufferService.ensureInitialized(reactApplicationContext)
      val times = com.sherpaonnx.video.VideoBufferService.keyframeTimes(bufferId, fromUs.toLong(), toUs.toLong(), maxCount.toInt())
      val arr = Arguments.createArray()
      for (t in times) arr.pushDouble(t.toDouble())
      promise.resolve(arr)
    } catch (e: Exception) {
      promise.reject("VIDEO_INTERNAL_ERROR", e.message, e)
    }
  }

  override fun configureCodecs(options: ReadableMap?, promise: Promise) {
    try {
      com.sherpaonnx.video.VideoBufferService.ensureInitialized(reactApplicationContext)
      fun str(map: ReadableMap?, key: String): String? =
        if (map != null && map.hasKey(key) && !map.isNull(key)) map.getString(key) else null
      fun budget(map: ReadableMap?, key: String): Int {
        if (map == null || !map.hasKey(key) || map.isNull(key)) return 0
        return map.getInt(key)
      }
      val video = if (options != null && options.hasKey("video") && !options.isNull("video")) {
        options.getMap("video")
      } else null
      val image = if (options != null && options.hasKey("image") && !options.isNull("image")) {
        options.getMap("image")
      } else null
      val budgets = if (options != null && options.hasKey("budgets") && !options.isNull("budgets")) {
        options.getMap("budgets")
      } else null
      val err = com.sherpaonnx.video.VideoBufferService.configureCodecs(
        str(video, "decode"),
        str(video, "display"),
        str(video, "encode"),
        str(image, "decode"),
        str(image, "encode"),
        budget(budgets, "hwVideoDecode"),
        budget(budgets, "hwVideoDisplay"),
        budget(budgets, "hwVideoEncode"),
        budget(budgets, "swVideoDecode"),
        budget(budgets, "swVideoEncode"),
        budget(budgets, "platformImageDecode"),
      )
      if (err != null) {
        promise.reject(err, "configureCodecs failed")
      } else {
        promise.resolve(null)
      }
    } catch (e: Exception) {
      promise.reject("CODEC_INVALID_ARGUMENT", e.message, e)
    }
  }

  override fun getCodecInfo(promise: Promise) {
    try {
      com.sherpaonnx.video.VideoBufferService.ensureInitialized(reactApplicationContext)
      val json = com.sherpaonnx.video.VideoBufferService.codecInfoJson() ?: "{}"
      promise.resolve(json)
    } catch (e: Exception) {
      promise.reject("CODEC_INVALID_ARGUMENT", e.message, e)
    }
  }

  override fun startLiveVideoAudioTap(
    videoBufferId: String,
    liveAudioBufferId: String,
    targetSampleRateHz: Double,
    promise: Promise,
  ) {
    runOffModuleThread("videoAudioTap:$videoBufferId", promise, "VIDEO_INTERNAL_ERROR") {
      try {
        com.sherpaonnx.video.VideoBufferService.ensureInitialized(reactApplicationContext)
        val raw = com.sherpaonnx.video.VideoBufferService.startLiveAudioTap(
          videoBufferId, liveAudioBufferId, targetSampleRateHz.toInt()
        )
        val err = raw?.get("errorCode") as? String
        if (!err.isNullOrEmpty()) {
          promise.reject(err, raw["errorMessage"] as? String ?: err)
        } else {
          val map = Arguments.createMap()
          // Media time of the tap's PCM sample 0 (the oldest audio the buffer held), µs.
          map.putDouble("mediaStartUs", ((raw?.get("mediaStartUs") as? Long) ?: 0L).toDouble())
          promise.resolve(map)
        }
      } catch (e: Exception) {
        promise.reject("VIDEO_INTERNAL_ERROR", e.message, e)
      }
    }
  }

  override fun stopLiveVideoAudioTap(videoBufferId: String, promise: Promise) {
    runOffModuleThread("videoAudioTap:$videoBufferId", promise, "VIDEO_INTERNAL_ERROR") {
      try {
        com.sherpaonnx.video.VideoBufferService.ensureInitialized(reactApplicationContext)
        com.sherpaonnx.video.VideoBufferService.stopLiveAudioTap(videoBufferId)
        promise.resolve(null)
      } catch (e: Exception) {
        promise.reject("VIDEO_INTERNAL_ERROR", e.message, e)
      }
    }
  }

  override fun releasePipelineVideoBuffer(bufferId: String, promise: Promise) {
    try {
      com.sherpaonnx.video.VideoBufferService.ensureInitialized(reactApplicationContext)
      com.sherpaonnx.video.VideoBufferService.release(bufferId)
      try {
        videoNofdPins.remove(bufferId)?.close()
      } catch (_: Exception) {
      }
      promise.resolve(null)
    } catch (e: Exception) {
      android.util.Log.w(
        "SherpaOnnx:video",
        "releasePipelineVideoBuffer fail bufferId=$bufferId: ${e.message}",
      )
      promise.reject("VIDEO_INTERNAL_ERROR", e.message, e)
    }
  }

  override fun createOfflineAudioBufferFromVideo(bufferId: String, options: ReadableMap?, promise: Promise) {
    val operationId =
      if (options != null && options.hasKey("operationId") && !options.isNull("operationId")) {
        options.getString("operationId") ?: "vid_aud_${java.util.UUID.randomUUID()}"
      } else {
        "vid_aud_${java.util.UUID.randomUUID()}"
      }
    val startUs =
      if (options != null && options.hasKey("startUs") && !options.isNull("startUs")) {
        options.getDouble("startUs").toLong()
      } else {
        0L
      }
    val endUs =
      if (options != null && options.hasKey("endUs") && !options.isNull("endUs")) {
        options.getDouble("endUs").toLong()
      } else {
        -1L
      }
    val targetRate =
      if (options != null && options.hasKey("targetSampleRateHz") && !options.isNull("targetSampleRateHz")) {
        options.getInt("targetSampleRateHz")
      } else {
        16000
      }
    val cancelFlag = java.util.concurrent.atomic.AtomicBoolean(false)
    decodeCancelFlags[operationId] = cancelFlag
    decodeExecutor.execute {
      val cancelFlagAddr = nativeAllocateCancelFlag()
      val cancelChecker = startNativeCancelBridge(cancelFlag, cancelFlagAddr, operationId)
      // Deleted in finally unless an mmap buffer took it over (also on exceptions/cancel).
      var pendingTmp: java.io.File? = null
      try {
        com.sherpaonnx.video.VideoBufferService.ensureInitialized(reactApplicationContext)
        val dir = com.sherpaonnx.audio.pipeline.PipelineAudioRegistry.cacheDir
          ?: reactApplicationContext.cacheDir
        val tmpF32 = java.io.File(dir, "vid_aud_${java.util.UUID.randomUUID()}.f32")
        pendingTmp = tmpF32
        val progressCallback = object {
          @Suppress("unused")
          fun onProgress(percent: Int, decodedUs: Long) {
            emitVideoAudioExtractProgress(operationId, percent, decodedUs)
          }
        }
        @Suppress("UNCHECKED_CAST")
        val raw = com.sherpaonnx.video.VideoBufferService.extractAudioFromVideo(
          bufferId, startUs, endUs, targetRate, tmpF32.absolutePath, cancelFlagAddr, progressCallback
        ) as? HashMap<String, Any>
        if (raw == null) {
          tmpF32.delete()
          promise.reject("VIDEO_INTERNAL_ERROR", "null extract result")
          return@execute
        }
        val err = raw["errorCode"] as? String
        if (!err.isNullOrEmpty()) {
          tmpF32.delete()
          promise.reject(err, raw["errorMessage"] as? String ?: err)
          return@execute
        }
        val numSamples = (raw["numSamples"] as? Long)?.toInt() ?: 0
        val sampleRate = (raw["sampleRate"] as? Long)?.toInt() ?: targetRate
        if (numSamples <= 0) {
          tmpF32.delete()
          promise.reject("VIDEO_AUDIO_DECODE_FAILED", "no samples in range")
          return@execute
        }
        val rawSize = numSamples.toLong() * 4
        val threshold = com.sherpaonnx.audio.pipeline.MmapThresholdPolicy.thresholdBytes(
          com.sherpaonnx.audio.pipeline.ThresholdPathType.FILE_ORIGIN
        )
        val entry = if (rawSize >= threshold) {
          com.sherpaonnx.audio.pipeline.PipelineAudioRegistry.createOfflineFromMmapFile(
            tmpF32.absolutePath, numSamples, sampleRate, 1
          ).also { pendingTmp = null }
        } else {
          val samples = FloatArray(numSamples)
          java.io.RandomAccessFile(tmpF32, "r").use { raf ->
            val buf = java.nio.ByteBuffer.allocate(numSamples * 4).order(java.nio.ByteOrder.LITTLE_ENDIAN)
            raf.channel.read(buf)
            buf.flip()
            buf.asFloatBuffer().get(samples)
          }
          tmpF32.delete()
          com.sherpaonnx.audio.pipeline.PipelineAudioRegistry.createOfflineFromFloatArray(
            samples, sampleRate, 1
          )
        }
        val map = entry.toWritableMap()
        map.putDouble("mediaStartUs", ((raw["mediaStartUs"] as? Long) ?: 0L).toDouble())
        map.putString("sourceCodec", raw["sourceCodec"] as? String ?: "")
        map.putInt("sourceSampleRate", (raw["sourceSampleRate"] as? Long)?.toInt() ?: 0)
        map.putInt("sourceChannels", (raw["sourceChannels"] as? Long)?.toInt() ?: 0)
        promise.resolve(map)
      } catch (e: Exception) {
        val msg = e.message ?: "extract failed"
        val code = if (e is com.sherpaonnx.errors.NativeCodedException && e.code.regionMatches(0, "VIDEO_", 0, 6)) e.code else "VIDEO_INTERNAL_ERROR"
        promise.reject(code, msg, e)
      } finally {
        pendingTmp?.delete()
        stopNativeCancelBridge(cancelChecker, operationId)
        nativeFreeCancelFlag(cancelFlagAddr)
        decodeCancelFlags.remove(operationId)
      }
    }
  }

  /** E23: the canvas and per-segment framing of an options map, `[w, h, bg, radius, (fit, x, y, zoom, crop) per segment]`. */
  private fun framingOf(options: ReadableMap?): DoubleArray? {
    if (options == null || !options.hasKey("framing") || options.isNull("framing")) return null
    val arr = options.getArray("framing") ?: return null
    return DoubleArray(arr.size()) { i -> arr.getDouble(i) }
  }

  /** E23: `canvas.background.color` as the caller wrote it (parsed natively), or null. */
  private fun canvasColorOf(options: ReadableMap?): String? {
    if (options == null || !options.hasKey("canvasColor") || options.isNull("canvasColor")) return null
    return options.getString("canvasColor")
  }

  /** getMaxConcurrentVideoDecoders (E24): the decoder budget for a stream. */
  override fun getMaxConcurrentVideoDecoders(options: ReadableMap, promise: Promise) {
    fun num(key: String, def: Double) =
      if (options.hasKey(key) && !options.isNull(key)) options.getDouble(key) else def
    val codec = if (options.hasKey("codec") && !options.isNull("codec")) options.getString("codec") ?: "h264" else "h264"
    decodeExecutor.execute {
      try {
        com.sherpaonnx.video.VideoBufferService.ensureInitialized(reactApplicationContext)
        val json = com.sherpaonnx.video.VideoBufferNative.nativeGetMaxConcurrentVideoDecoders(
          codec,
          num("width", 1280.0).toInt(),
          num("height", 720.0).toInt(),
          num("fps", 30.0),
        )
        promise.resolve(com.sherpaonnx.video.preview.VideoPreviewService.jsonToMap(json))
      } catch (e: Exception) {
        promise.reject("VIDEO_INTERNAL_ERROR", e.message ?: "decoder budget", e)
      }
    }
  }

  /** getHdrExportSupport (E25): keep-HDR export on this device (the export's own encoder decision). */
  override fun getHdrExportSupport(promise: Promise) {
    decodeExecutor.execute {
      try {
        com.sherpaonnx.video.VideoBufferService.ensureInitialized(reactApplicationContext)
        val json = com.sherpaonnx.video.VideoBufferNative.nativeGetHdrExportSupport()
        promise.resolve(com.sherpaonnx.video.preview.VideoPreviewService.jsonToMap(json))
      } catch (e: Exception) {
        promise.reject("VIDEO_INTERNAL_ERROR", e.message ?: "hdr export support", e)
      }
    }
  }

  /** getExportOutputSize (E23): the size an export of `maxSide` and the canvas has. */
  override fun getExportOutputSize(
    bufferId: String,
    options: ReadableMap?,
    promise: Promise
  ) {
    val maxSide =
      if (options != null && options.hasKey("maxSide") && !options.isNull("maxSide")) {
        options.getDouble("maxSide").toInt()
      } else {
        0
      }
    val framing = framingOf(options)
    val canvasColor = canvasColorOf(options)
    decodeExecutor.execute {
      try {
        com.sherpaonnx.video.VideoBufferService.ensureInitialized(reactApplicationContext)
        @Suppress("UNCHECKED_CAST")
        val raw = com.sherpaonnx.video.VideoBufferNative.nativeGetExportOutputSize(
          bufferId, maxSide, framing, canvasColor,
        ) as? HashMap<String, Any>
        val err = raw?.get("errorCode") as? String
        if (raw == null) {
          promise.reject("VIDEO_INTERNAL_ERROR", "null size result")
        } else if (!err.isNullOrEmpty()) {
          promise.reject(err, raw["errorMessage"] as? String ?: err)
        } else {
          promise.resolve(Arguments.createMap().apply {
            putInt("width", (raw["width"] as? Number)?.toInt() ?: 0)
            putInt("height", (raw["height"] as? Number)?.toInt() ?: 0)
          })
        }
      } catch (e: Exception) {
        promise.reject("VIDEO_INTERNAL_ERROR", e.message ?: "size failed", e)
      }
    }
  }

  /**
   * exportVideoFrame (G5): the composited still at `ptsUs` on the output
   * timeline of a composition (segments, overlays, maxSide), rendered on the
   * GPU into a new image buffer. Resolves `{ imageBufferId }`.
   */
  override fun renderVideoFrame(
    bufferId: String,
    ptsUs: Double,
    options: ReadableMap?,
    promise: Promise
  ) {
    fun num(key: String, def: Double) =
      if (options != null && options.hasKey(key) && !options.isNull(key)) options.getDouble(key) else def
    val decodePolicy =
      if (options != null && options.hasKey("decodePolicy") && !options.isNull("decodePolicy")) {
        options.getString("decodePolicy")
      } else {
        null
      }
    val segments =
      if (options != null && options.hasKey("segments") && !options.isNull("segments")) {
        val arr = options.getArray("segments")
        if (arr == null) null else LongArray(arr.size()) { i -> arr.getDouble(i).toLong() }
      } else {
        null
      }
    val overlaySources = mutableListOf<com.sherpaonnx.fileio.DemuxableOpenedSource>()
    val paths = ArrayList<String>()
    val times = ArrayList<Long>()
    val rects = ArrayList<Double>()
    val textsJson: String?
    val compositionJson: String?
    try {
      val arr = if (options != null && options.hasKey("overlays") && !options.isNull("overlays")) {
        options.getArray("overlays")
      } else {
        null
      }
      if (arr != null) {
        for (i in 0 until arr.size()) {
          val o = arr.getMap(i) ?: continue
          val image = o.getMap("image")
            ?: throw com.sherpaonnx.fileio.FileIOException(
              "VIDEO_INVALID_ARGUMENT",
              "overlay $i: image is required",
            )
          val opened = fileIOHelper.resolveDemuxableSource(image)
          overlaySources.add(opened)
          paths.add(opened.path)
          fun onum(key: String, def: Double) =
            if (o.hasKey(key) && !o.isNull(key)) o.getDouble(key) else def
          times.add(onum("fromUs", 0.0).toLong())
          times.add(onum("toUs", 0.0).toLong())
          rects.add(onum("x", 0.0))
          rects.add(onum("y", 0.0))
          rects.add(onum("w", 1.0))
          rects.add(onum("h", 1.0))
          rects.add(onum("opacity", 1.0))
        }
      }
      textsJson = com.sherpaonnx.video.VideoExportTexts.toJson(
        if (options != null && options.hasKey("texts") && !options.isNull("texts")) {
          options.getArray("texts")
        } else {
          null
        },
        { fileIOHelper.resolveDemuxableSource(it) },
        overlaySources,
      )
      compositionJson = com.sherpaonnx.video.VideoExportComposition.toJson(
        options,
        { fileIOHelper.resolveDemuxableSource(it) },
        overlaySources,
      )
    } catch (e: com.sherpaonnx.fileio.FileIOException) {
      overlaySources.forEach { runCatching { it.close() } }
      promise.reject(e.code, e.message, e)
      return
    } catch (e: Exception) {
      overlaySources.forEach { runCatching { it.close() } }
      promise.reject("VIDEO_INVALID_ARGUMENT", e.message ?: "overlay image", e)
      return
    }
    decodeExecutor.execute {
      try {
        com.sherpaonnx.video.VideoBufferService.ensureInitialized(reactApplicationContext)
        @Suppress("UNCHECKED_CAST")
        val raw = com.sherpaonnx.video.VideoBufferNative.nativeRenderVideoFrame(
          bufferId,
          ptsUs.toLong(),
          num("fromUs", 0.0).toLong(),
          num("toUs", -1.0).toLong(),
          num("maxSide", 0.0).toInt(),
          decodePolicy,
          segments,
          if (paths.isEmpty()) null else paths.toTypedArray(),
          if (times.isEmpty()) null else times.toLongArray(),
          if (rects.isEmpty()) null else rects.toDoubleArray(),
          textsJson,
          framingOf(options),
          canvasColorOf(options),
          compositionJson,
        ) as? HashMap<String, Any>
        val err = raw?.get("errorCode") as? String
        if (raw == null) {
          promise.reject("VIDEO_INTERNAL_ERROR", "null render result")
        } else if (!err.isNullOrEmpty()) {
          promise.reject(err, raw["errorMessage"] as? String ?: err)
        } else {
          promise.resolve(Arguments.createMap().apply {
            putString("imageBufferId", raw["imageBufferId"] as? String)
          })
        }
      } catch (e: Exception) {
        val msg = e.message ?: "render failed"
        val code = if (e is com.sherpaonnx.errors.NativeCodedException && e.code.regionMatches(0, "VIDEO_", 0, 6)) e.code else "VIDEO_INTERNAL_ERROR"
        promise.reject(code, msg, e)
      } finally {
        overlaySources.forEach { runCatching { it.close() } }
      }
    }
  }

  /**
   * renderVideoThumbnails (G6): the composition's frames at `timesUs`, small,
   * rendered on the GPU into one image buffer (frame i = thumbnail i).
   */
  override fun renderVideoThumbnails(
    bufferId: String,
    timesUs: ReadableArray,
    options: ReadableMap?,
    promise: Promise
  ) {
    fun num(key: String, def: Double) =
      if (options != null && options.hasKey(key) && !options.isNull(key)) options.getDouble(key) else def
    val decodePolicy =
      if (options != null && options.hasKey("decodePolicy") && !options.isNull("decodePolicy")) {
        options.getString("decodePolicy")
      } else {
        null
      }
    val segments =
      if (options != null && options.hasKey("segments") && !options.isNull("segments")) {
        val arr = options.getArray("segments")
        if (arr == null) null else LongArray(arr.size()) { i -> arr.getDouble(i).toLong() }
      } else {
        null
      }
    val times = LongArray(timesUs.size()) { i -> timesUs.getDouble(i).toLong() }
    val opened = mutableListOf<com.sherpaonnx.fileio.DemuxableOpenedSource>()
    val compositionJson: String?
    try {
      compositionJson = com.sherpaonnx.video.VideoExportComposition.toJson(
        options,
        { fileIOHelper.resolveDemuxableSource(it) },
        opened,
      )
    } catch (e: com.sherpaonnx.fileio.FileIOException) {
      opened.forEach { runCatching { it.close() } }
      promise.reject(e.code, e.message, e)
      return
    } catch (e: Exception) {
      opened.forEach { runCatching { it.close() } }
      promise.reject("VIDEO_INVALID_ARGUMENT", e.message ?: "composition", e)
      return
    }
    decodeExecutor.execute {
      try {
        com.sherpaonnx.video.VideoBufferService.ensureInitialized(reactApplicationContext)
        val json = com.sherpaonnx.video.VideoBufferNative.nativeRenderVideoThumbnails(
          bufferId,
          times,
          num("fromUs", 0.0).toLong(),
          num("toUs", -1.0).toLong(),
          num("maxSide", 160.0).toInt(),
          decodePolicy,
          segments,
          framingOf(options),
          canvasColorOf(options),
          compositionJson,
        )
        val map = com.sherpaonnx.video.preview.VideoPreviewService.jsonToMap(json)
        val err = if (map.hasKey("errorCode")) map.getString("errorCode") else null
        if (!err.isNullOrEmpty()) {
          promise.reject(err, if (map.hasKey("errorMessage")) map.getString("errorMessage") else err)
        } else {
          promise.resolve(map)
        }
      } catch (e: Exception) {
        val msg = e.message ?: "thumbnails failed"
        val code = if (e is com.sherpaonnx.errors.NativeCodedException && e.code.regionMatches(0, "VIDEO_", 0, 6)) e.code else "VIDEO_INTERNAL_ERROR"
        promise.reject(code, msg, e)
      } finally {
        opened.forEach { runCatching { it.close() } }
      }
    }
  }

  override fun exportVideo(
    bufferId: String,
    destination: ReadableMap,
    format: String,
    options: ReadableMap?,
    promise: Promise
  ) {
    val operationId =
      if (options != null && options.hasKey("operationId") && !options.isNull("operationId")) {
        options.getString("operationId") ?: "vid_exp_${java.util.UUID.randomUUID()}"
      } else {
        "vid_exp_${java.util.UUID.randomUUID()}"
      }
    val codec =
      if (options != null && options.hasKey("codec") && !options.isNull("codec")) {
        options.getString("codec") ?: "h264"
      } else {
        "h264"
      }
    val bitrate =
      if (options != null && options.hasKey("bitrate") && !options.isNull("bitrate")) {
        options.getDouble("bitrate").toInt()
      } else {
        2_000_000
      }
    val fromUs =
      if (options != null && options.hasKey("fromUs") && !options.isNull("fromUs")) {
        options.getDouble("fromUs").toLong()
      } else {
        -1L
      }
    val toUs =
      if (options != null && options.hasKey("toUs") && !options.isNull("toUs")) {
        options.getDouble("toUs").toLong()
      } else {
        -1L
      }
    val maxSide =
      if (options != null && options.hasKey("maxSide") && !options.isNull("maxSide")) {
        options.getDouble("maxSide").toInt()
      } else {
        0
      }
    val fmt = format.lowercase()
    val ext = when (fmt) {
      "mov" -> "mov"
      "mkv" -> "mkv"
      "webm" -> "webm"
      else -> "mp4"
    }
    val decodePolicy =
      if (options != null && options.hasKey("decodePolicy") && !options.isNull("decodePolicy")) {
        options.getString("decodePolicy")
      } else {
        null
      }
    val encodePolicy =
      if (options != null && options.hasKey("encodePolicy") && !options.isNull("encodePolicy")) {
        options.getString("encodePolicy")
      } else {
        null
      }
    val audioSource =
      if (options != null && options.hasKey("audioSource") && !options.isNull("audioSource")) {
        options.getString("audioSource") ?: "track"
      } else {
        "track"
      }
    val audioBufferId =
      if (audioSource == "mix" && options != null && options.hasKey("audioMixerId") &&
        !options.isNull("audioMixerId")
      ) {
        // The native side reads the mixer id from the buffer-id slot for `mix`.
        options.getString("audioMixerId")
      } else if (options != null && options.hasKey("audioBufferId") && !options.isNull("audioBufferId")) {
        options.getString("audioBufferId")
      } else {
        null
      }
    val segments =
      if (options != null && options.hasKey("segments") && !options.isNull("segments")) {
        val arr = options.getArray("segments")
        if (arr == null) null else LongArray(arr.size()) { i -> arr.getDouble(i).toLong() }
      } else {
        null
      }
    val textTracks =
      try {
        if (options != null && options.hasKey("textTracks") && !options.isNull("textTracks")) {
          options.getArray("textTracks")?.let {
            com.sherpaonnx.video.VideoExportTextTracks.fromReadableArray(it)
          }
        } else {
          null
        }
      } catch (e: Exception) {
        promise.reject("VIDEO_INVALID_ARGUMENT", e.message ?: "textTracks", e)
        return
      }
    val overlayMaps = mutableListOf<ReadableMap>()
    if (options != null && options.hasKey("overlays") && !options.isNull("overlays")) {
      val arr = options.getArray("overlays")
      if (arr != null) {
        for (i in 0 until arr.size()) {
          arr.getMap(i)?.let { overlayMaps.add(it) }
        }
      }
    }
    val dest: ResolvedDestination
    try {
      dest = resolveDestinationForSave(destination, ext)
    } catch (e: com.sherpaonnx.fileio.FileIOException) {
      android.util.Log.w("SherpaOnnx:video", "exportVideo dest fileio: ${e.message}")
      promise.reject(e.code, e.message, e)
      return
    } catch (e: Exception) {
      android.util.Log.w("SherpaOnnx:video", "exportVideo dest fail: ${e.message}")
      promise.reject("VIDEO_INTERNAL_ERROR", e.message, e)
      return
    }
    // Overlay images are read by native code: resolve every FileSource to a path first.
    val overlaySources = mutableListOf<com.sherpaonnx.fileio.DemuxableOpenedSource>()
    val overlayPaths: Array<String>?
    val overlayTimes: LongArray?
    val overlayRects: DoubleArray?
    try {
      val n = overlayMaps.size
      val paths = ArrayList<String>(n)
      overlayTimes = if (n > 0) LongArray(n * 2) else null
      overlayRects = if (n > 0) DoubleArray(n * 5) else null
      for ((i, o) in overlayMaps.withIndex()) {
        val image = o.getMap("image")
          ?: throw com.sherpaonnx.fileio.FileIOException(
            "VIDEO_INVALID_ARGUMENT",
            "overlay $i: image is required",
          )
        val opened = fileIOHelper.resolveDemuxableSource(image)
        overlaySources.add(opened)
        paths.add(opened.path)
        fun num(key: String, def: Double) =
          if (o.hasKey(key) && !o.isNull(key)) o.getDouble(key) else def
        overlayTimes!![i * 2] = num("fromUs", 0.0).toLong()
        overlayTimes[i * 2 + 1] = num("toUs", 0.0).toLong()
        overlayRects!![i * 5] = num("x", 0.0)
        overlayRects[i * 5 + 1] = num("y", 0.0)
        overlayRects[i * 5 + 2] = num("w", 1.0)
        overlayRects[i * 5 + 3] = num("h", 1.0)
        overlayRects[i * 5 + 4] = num("opacity", 1.0)
      }
      overlayPaths = if (n > 0) paths.toTypedArray() else null
    } catch (e: com.sherpaonnx.fileio.FileIOException) {
      overlaySources.forEach { runCatching { it.close() } }
      cleanupSaveDestination(dest)
      android.util.Log.w("SherpaOnnx:video", "exportVideo overlay fileio: ${e.message}")
      promise.reject(e.code, e.message, e)
      return
    } catch (e: Exception) {
      overlaySources.forEach { runCatching { it.close() } }
      cleanupSaveDestination(dest)
      android.util.Log.w("SherpaOnnx:video", "exportVideo overlay: ${e.message}")
      promise.reject("VIDEO_INVALID_ARGUMENT", e.message ?: "overlay image", e)
      return
    }
    // E26 texts: one JSON string for the native text stage; font files resolved to paths.
    val textsJson: String?
    try {
      textsJson = com.sherpaonnx.video.VideoExportTexts.toJson(
        if (options != null && options.hasKey("texts") && !options.isNull("texts")) {
          options.getArray("texts")
        } else {
          null
        },
        { fileIOHelper.resolveDemuxableSource(it) },
        overlaySources,
      )
    } catch (e: com.sherpaonnx.fileio.FileIOException) {
      overlaySources.forEach { runCatching { it.close() } }
      cleanupSaveDestination(dest)
      promise.reject(e.code, e.message, e)
      return
    } catch (e: Exception) {
      overlaySources.forEach { runCatching { it.close() } }
      cleanupSaveDestination(dest)
      promise.reject("VIDEO_INVALID_ARGUMENT", e.message ?: "texts", e)
      return
    }
    // E24 sources and layers: one JSON object; image files resolved to paths.
    val compositionJson: String?
    try {
      compositionJson = com.sherpaonnx.video.VideoExportComposition.toJson(
        options,
        { fileIOHelper.resolveDemuxableSource(it) },
        overlaySources,
      )
    } catch (e: com.sherpaonnx.fileio.FileIOException) {
      overlaySources.forEach { runCatching { it.close() } }
      cleanupSaveDestination(dest)
      promise.reject(e.code, e.message, e)
      return
    } catch (e: Exception) {
      overlaySources.forEach { runCatching { it.close() } }
      cleanupSaveDestination(dest)
      promise.reject("VIDEO_INVALID_ARGUMENT", e.message ?: "composition", e)
      return
    }
    val cancelFlag = java.util.concurrent.atomic.AtomicBoolean(false)
    decodeCancelFlags[operationId] = cancelFlag
    decodeExecutor.execute {
      val cancelFlagAddr = nativeAllocateCancelFlag()
      val cancelChecker = startNativeCancelBridge(cancelFlag, cancelFlagAddr, operationId)
      // A content-URI destination is copied after the encode: hold 100 % until then.
      val copiesAfterEncode = dest.tmpFile != null
      var lastEncodedUs = 0L
      // What the destination named before the export wrote to it (see cleanupOutputFile).
      var before: OutputSnapshot? = null
      try {
        com.sherpaonnx.video.VideoBufferService.ensureInitialized(reactApplicationContext)
        val progressCallback = com.sherpaonnx.video.VideoExportProgress { percent, encodedUs, phase ->
          lastEncodedUs = encodedUs
          if (percent >= 100 && copiesAfterEncode) {
            emitVideoExportProgress(operationId, 99, encodedUs, "finishing")
          } else {
            emitVideoExportProgress(operationId, percent, encodedUs, phase)
          }
        }
        before = snapshotOutput(dest.outputPath)
        dest.prepareForOverwrite()
        @Suppress("UNCHECKED_CAST")
        val raw = com.sherpaonnx.video.VideoBufferService.exportVideo(
          bufferId,
          dest.outputPath,
          fmt,
          codec,
          bitrate,
          fromUs,
          toUs,
          maxSide,
          cancelFlagAddr,
          progressCallback,
          decodePolicy,
          encodePolicy,
          audioSource,
          audioBufferId,
          segments,
          overlayPaths,
          overlayTimes,
          overlayRects,
          textTracks,
          textsJson,
          framingOf(options),
          canvasColorOf(options),
          compositionJson,
        ) as? HashMap<String, Any>
        if (raw == null) {
          cleanupOutputFile(dest.outputPath, before)
          android.util.Log.w(
            "SherpaOnnx:video",
            "exportVideo null result op=$operationId",
          )
          promise.reject("VIDEO_INTERNAL_ERROR", "null export result")
          return@execute
        }
        val err = raw["errorCode"] as? String
        if (!err.isNullOrEmpty()) {
          cleanupOutputFile(dest.outputPath, before)
          val errMsg = raw["errorMessage"] as? String ?: err
          // A codec rejection names the limit in its message (no paths in it);
          // other failures keep the code only.
          val codecDetail =
            if ((raw["codecReason"] as? String).isNullOrEmpty()) "" else " message=$errMsg"
          android.util.Log.w(
            "SherpaOnnx:video",
            "exportVideo err op=$operationId code=$err$codecDetail",
          )
          promise.reject(err, errMsg)
          return@execute
        }
        copyTmpToStreamIfNeeded(dest)
        if (copiesAfterEncode) {
          emitVideoExportProgress(operationId, 100, lastEncodedUs, "finishing")
        }
        val outputKind = sanitizeOutputKind(dest)
        val outputPath = sanitizeResolvedOutputPath(dest)
        val result = Arguments.createMap().apply {
          putString("outputKind", outputKind)
          putString("outputPath", outputPath)
          (raw["report"] as? String)?.let { putString("report", it) }
        }
        promise.resolve(result)
      } catch (e: com.sherpaonnx.fileio.FileIOException) {
        cleanupOutputFile(dest.outputPath, before)
        android.util.Log.w("SherpaOnnx:video", "exportVideo fileio op=$operationId: ${e.message}")
        promise.reject(e.code, e.message, e)
      } catch (e: Exception) {
        cleanupOutputFile(dest.outputPath, before)
        val msg = e.message ?: "export failed"
        val code = if (e is com.sherpaonnx.errors.NativeCodedException && e.code.regionMatches(0, "VIDEO_", 0, 6)) e.code else "VIDEO_INTERNAL_ERROR"
        android.util.Log.w("SherpaOnnx:video", "exportVideo fail op=$operationId: $msg")
        promise.reject(code, msg, e)
      } finally {
        stopNativeCancelBridge(cancelChecker, operationId)
        nativeFreeCancelFlag(cancelFlagAddr)
        decodeCancelFlags.remove(operationId)
        cleanupSaveDestination(dest)
        overlaySources.forEach { runCatching { it.close() } }
      }
    }
  }

  override fun createVideoPreviewPlayer(bufferId: String, options: ReadableMap?, promise: Promise) {
    try {
      com.sherpaonnx.video.preview.VideoPreviewService.ensure(reactApplicationContext)
      val map = com.sherpaonnx.video.preview.VideoPreviewService.create(bufferId, options)
      val err = if (map.hasKey("errorCode")) map.getString("errorCode") else null
      if (!err.isNullOrEmpty()) {
        promise.reject(err, if (map.hasKey("message")) map.getString("message") else err)
        return
      }
      promise.resolve(map)
    } catch (e: Exception) {
      promise.reject("VIDEO_PREVIEW_INVALID_STATE", e.message, e)
    }
  }

  override fun videoPreviewSetComposition(playerId: String, composition: ReadableMap?, promise: Promise) {
    val sources = mutableListOf<com.sherpaonnx.fileio.DemuxableOpenedSource>()
    try {
      com.sherpaonnx.video.preview.VideoPreviewService.ensure(reactApplicationContext)
      val segArr =
        if (composition != null && composition.hasKey("segments") && !composition.isNull("segments")) {
          composition.getArray("segments")
        } else {
          null
        }
      val segments = DoubleArray(segArr?.size() ?: 0) { segArr!!.getDouble(it) }
      val overlayArr =
        if (composition != null && composition.hasKey("overlays") && !composition.isNull("overlays")) {
          composition.getArray("overlays")
        } else {
          null
        }
      val n = overlayArr?.size() ?: 0
      val numbers = DoubleArray(n * 7)
      val paths = ArrayList<String>(n)
      for (i in 0 until n) {
        val o = overlayArr!!.getMap(i)
        val image = o?.getMap("image")
          ?: throw com.sherpaonnx.fileio.FileIOException(
            "VIDEO_INVALID_ARGUMENT",
            "overlay $i: image is required",
          )
        val opened = fileIOHelper.resolveDemuxableSource(image)
        sources.add(opened)
        paths.add(opened.path)
        fun num(key: String, def: Double) =
          if (o.hasKey(key) && !o.isNull(key)) o.getDouble(key) else def
        numbers[i * 7] = num("fromUs", 0.0)
        numbers[i * 7 + 1] = num("toUs", 0.0)
        numbers[i * 7 + 2] = num("x", 0.0)
        numbers[i * 7 + 3] = num("y", 0.0)
        numbers[i * 7 + 4] = num("w", 1.0)
        numbers[i * 7 + 5] = num("h", 1.0)
        numbers[i * 7 + 6] = num("opacity", 1.0)
      }
      val audio =
        if (composition != null && composition.hasKey("audio") && !composition.isNull("audio")) {
          composition.getString("audio") ?: "track"
        } else {
          "track"
        }
      // E24: image files of the composition resolved to paths (decoded during this call).
      val compositionJson = com.sherpaonnx.video.VideoExportComposition.toJson(
        composition,
        { fileIOHelper.resolveDemuxableSource(it) },
        sources,
      )
      val map = com.sherpaonnx.video.preview.VideoPreviewService.setComposition(
        playerId, segments, numbers, paths.toTypedArray(), audio, framingOf(composition),
        canvasColorOf(composition), compositionJson,
      )
      val err = if (map.hasKey("errorCode")) map.getString("errorCode") else null
      if (!err.isNullOrEmpty()) {
        promise.reject(err, if (map.hasKey("message")) map.getString("message") else err)
        return
      }
      promise.resolve(map)
    } catch (e: com.sherpaonnx.fileio.FileIOException) {
      promise.reject(e.code, e.message, e)
    } catch (e: Exception) {
      promise.reject("VIDEO_PREVIEW_INVALID_STATE", e.message, e)
    } finally {
      sources.forEach { runCatching { it.close() } }
    }
  }

  override fun videoPreviewPlay(playerId: String, requestId: String, promise: Promise) {
    try {
      com.sherpaonnx.video.preview.VideoPreviewService.ensure(reactApplicationContext)
      val map = com.sherpaonnx.video.preview.VideoPreviewService.command(playerId, "play")
      val err = if (map.hasKey("errorCode")) map.getString("errorCode") else null
      if (!err.isNullOrEmpty()) {
        promise.reject(err, if (map.hasKey("message")) map.getString("message") else err)
      } else {
        promise.resolve(map)
      }
    } catch (e: Exception) {
      promise.reject("VIDEO_PREVIEW_INVALID_STATE", e.message, e)
    }
  }

  override fun videoPreviewPause(playerId: String, requestId: String, promise: Promise) {
    try {
      com.sherpaonnx.video.preview.VideoPreviewService.ensure(reactApplicationContext)
      val map = com.sherpaonnx.video.preview.VideoPreviewService.command(playerId, "pause")
      val err = if (map.hasKey("errorCode")) map.getString("errorCode") else null
      if (!err.isNullOrEmpty()) {
        promise.reject(err, if (map.hasKey("message")) map.getString("message") else err)
      } else {
        promise.resolve(map)
      }
    } catch (e: Exception) {
      promise.reject("VIDEO_PREVIEW_INVALID_STATE", e.message, e)
    }
  }

  override fun videoPreviewSeek(
    playerId: String,
    positionUs: Double,
    mode: String,
    relative: Boolean,
    requestId: String,
    promise: Promise,
  ) {
    try {
      com.sherpaonnx.video.preview.VideoPreviewService.ensure(reactApplicationContext)
      // Resolves when the seek ends (or rejects), from the native player.
      com.sherpaonnx.video.preview.VideoPreviewService.seek(
        playerId, positionUs, mode, relative, requestId, promise,
      )
    } catch (e: Exception) {
      promise.reject("VIDEO_PREVIEW_INVALID_STATE", e.message, e)
    }
  }

  override fun videoPreviewSeekToLiveEdge(playerId: String, requestId: String, promise: Promise) {
    try {
      com.sherpaonnx.video.preview.VideoPreviewService.ensure(reactApplicationContext)
      com.sherpaonnx.video.preview.VideoPreviewService.seekCommand(
        playerId, "seekToLiveEdge", "", requestId, promise,
      )
    } catch (e: Exception) {
      promise.reject("VIDEO_PREVIEW_INVALID_STATE", e.message, e)
    }
  }

  override fun videoPreviewStepFrame(playerId: String, direction: Double, requestId: String, promise: Promise) {
    try {
      com.sherpaonnx.video.preview.VideoPreviewService.ensure(reactApplicationContext)
      com.sherpaonnx.video.preview.VideoPreviewService.seekCommand(
        playerId, "stepFrame", if (direction < 0) "-1" else "1", requestId, promise,
      )
    } catch (e: Exception) {
      promise.reject("VIDEO_PREVIEW_INVALID_STATE", e.message, e)
    }
  }

  override fun videoPreviewSetVolume(playerId: String, volume: Double, promise: Promise) {
    try {
      com.sherpaonnx.video.preview.VideoPreviewService.ensure(reactApplicationContext)
      com.sherpaonnx.video.preview.VideoPreviewService.setVolume(playerId, volume)
      promise.resolve(null)
    } catch (e: Exception) {
      promise.reject("VIDEO_PREVIEW_INVALID_STATE", e.message, e)
    }
  }

  override fun videoPreviewSetMuted(playerId: String, muted: Boolean, promise: Promise) {
    try {
      com.sherpaonnx.video.preview.VideoPreviewService.ensure(reactApplicationContext)
      com.sherpaonnx.video.preview.VideoPreviewService.setMuted(playerId, muted)
      promise.resolve(null)
    } catch (e: Exception) {
      promise.reject("VIDEO_PREVIEW_INVALID_STATE", e.message, e)
    }
  }

  override fun videoPreviewSetLoop(playerId: String, loop: Boolean, promise: Promise) {
    try {
      com.sherpaonnx.video.preview.VideoPreviewService.ensure(reactApplicationContext)
      com.sherpaonnx.video.preview.VideoPreviewService.setLoop(playerId, loop)
      promise.resolve(null)
    } catch (e: Exception) {
      promise.reject("VIDEO_PREVIEW_INVALID_STATE", e.message, e)
    }
  }

  override fun getVideoPreviewPlayerStatus(playerId: String, promise: Promise) {
    try {
      com.sherpaonnx.video.preview.VideoPreviewService.ensure(reactApplicationContext)
      promise.resolve(com.sherpaonnx.video.preview.VideoPreviewService.snapshot(playerId))
    } catch (e: Exception) {
      promise.reject("VIDEO_PREVIEW_NOT_FOUND", e.message, e)
    }
  }

  override fun videoPreviewCaptureFrame(playerId: String, options: ReadableMap?, promise: Promise) {
    try {
      com.sherpaonnx.video.preview.VideoPreviewService.ensure(reactApplicationContext)
      val compareTo =
        if (options != null && options.hasKey("compareTo") && !options.isNull("compareTo")) {
          options.getString("compareTo") ?: ""
        } else {
          ""
        }
      promise.resolve(
        com.sherpaonnx.video.preview.VideoPreviewService.captureFrame(playerId, compareTo)
      )
    } catch (e: Exception) {
      promise.reject("VIDEO_PREVIEW_INVALID_STATE", e.message, e)
    }
  }

  override fun destroyVideoPreviewPlayer(playerId: String, promise: Promise) {
    try {
      com.sherpaonnx.video.preview.VideoPreviewService.ensure(reactApplicationContext)
      com.sherpaonnx.video.preview.VideoPreviewService.release(playerId)
      promise.resolve(null)
    } catch (e: Exception) {
      promise.reject("VIDEO_PREVIEW_INVALID_STATE", e.message, e)
    }
  }

  // ==================== Audio mixer (E21) ====================

  /** A mixer file source as a path FFmpeg opens (fd sources through /proc/self/fd). */
  private fun resolveMixFile(source: ReadableMap): com.sherpaonnx.audiomix.AudioMixService.ResolvedFile {
    val handle = fileIOHelper.resolveSource(source)
    val decodable = try {
      resolveDecodableSource(handle, source)
    } catch (e: Exception) {
      try { handle.close() } catch (_: Exception) {}
      throw e
    }
    val path = decodable.path ?: "/proc/self/fd/${decodable.fd}"
    return com.sherpaonnx.audiomix.AudioMixService.ResolvedFile(path) {
      try { handle.close() } catch (_: Exception) {}
      try { decodable.tempFile?.delete() } catch (_: Exception) {}
    }
  }

  private fun mixSpoolDir(): String =
    (com.sherpaonnx.audio.pipeline.PipelineAudioRegistry.cacheDir ?: reactApplicationContext.cacheDir).absolutePath

  override fun createAudioMixer(plan: ReadableMap, promise: Promise) {
    com.sherpaonnx.audiomix.AudioMixService.create(plan, mixSpoolDir(), ::resolveMixFile, promise)
  }

  override fun updateAudioMixer(mixerId: String, plan: ReadableMap, promise: Promise) {
    com.sherpaonnx.audiomix.AudioMixService.update(mixerId, plan, ::resolveMixFile, promise)
  }

  override fun renderAudioMixerToBuffer(mixerId: String, fromUs: Double, toUs: Double, promise: Promise) {
    com.sherpaonnx.audiomix.AudioMixService.renderToBuffer(mixerId, fromUs, toUs, mixSpoolDir(), promise)
  }

  override fun measureAudioMixer(mixerId: String, ranges: ReadableArray, promise: Promise) {
    com.sherpaonnx.audiomix.AudioMixService.measure(mixerId, ranges, promise)
  }

  override fun audioMixerCommand(mixerId: String, command: String, arg: Double, promise: Promise) {
    com.sherpaonnx.audiomix.AudioMixService.command(mixerId, command, arg, promise)
  }

  override fun getAudioMixerStatus(mixerId: String, promise: Promise) {
    com.sherpaonnx.audiomix.AudioMixService.status(mixerId, promise)
  }

  override fun attachAudioMixerToPreview(mixerId: String, playerId: String, promise: Promise) {
    com.sherpaonnx.audiomix.AudioMixService.attachPreview(mixerId, playerId, promise)
  }

  override fun destroyAudioMixer(mixerId: String, promise: Promise) {
    com.sherpaonnx.audiomix.AudioMixService.release(mixerId, promise)
  }

  // ==================== Audio peaks (E11) ====================

  override fun computeAudioPeaks(request: ReadableMap, promise: Promise) {
    com.sherpaonnx.audiopeaks.AudioPeaksService.compute(request, ::resolveMixFile, promise)
  }

  override fun renderAudioPeaksImage(
    peaksId: String,
    numbers: ReadableArray,
    waveColor: String,
    backgroundColor: String,
    promise: Promise,
  ) {
    com.sherpaonnx.audiopeaks.AudioPeaksService.renderImage(
      peaksId, numbers, waveColor, backgroundColor, promise,
    )
  }

  override fun cancelAudioPeaks(operationId: String, promise: Promise) {
    com.sherpaonnx.audiopeaks.AudioPeaksService.cancel(operationId)
    promise.resolve(null)
  }

  override fun destroyAudioPeaks(peaksId: String, promise: Promise) {
    com.sherpaonnx.audiopeaks.AudioPeaksService.release(peaksId, promise)
  }

  override fun getAudioPeaksStats(promise: Promise) {
    com.sherpaonnx.audiopeaks.AudioPeaksService.stats(promise)
  }

  override fun createOfflineImageBufferFromVideo(bufferId: String, options: ReadableMap?, promise: Promise) {
    val operationId =
      if (options != null && options.hasKey("operationId") && !options.isNull("operationId")) {
        options.getString("operationId") ?: "vid_img_${java.util.UUID.randomUUID()}"
      } else {
        "vid_img_${java.util.UUID.randomUUID()}"
      }
    val sampling = if (options != null && options.hasKey("sampling")) options.getInt("sampling") else 0
    val uniform = if (options != null && options.hasKey("uniformCount")) options.getInt("uniformCount") else 0
    val fps = if (options != null && options.hasKey("fps")) options.getDouble("fps") else 0.0
    val maxSide = if (options != null && options.hasKey("maxSide")) options.getInt("maxSide") else 0
    var times: LongArray? = null
    if (options != null && options.hasKey("timesUs") && !options.isNull("timesUs")) {
      val arr = options.getArray("timesUs")
      if (arr != null && arr.size() > 0) {
        times = LongArray(arr.size()) { i -> arr.getDouble(i).toLong() }
      }
    }
    val cancelFlag = java.util.concurrent.atomic.AtomicBoolean(false)
    decodeCancelFlags[operationId] = cancelFlag
    decodeExecutor.execute {
      val cancelFlagAddr = nativeAllocateCancelFlag()
      val cancelChecker = startNativeCancelBridge(cancelFlag, cancelFlagAddr, operationId)
      try {
        com.sherpaonnx.video.VideoBufferService.ensureInitialized(reactApplicationContext)
        val progressCallback = object {
          @Suppress("unused")
          fun onProgress(percent: Int, completed: Int, total: Int, ptsUs: Long) {
            emitImageFromVideoProgress(operationId, percent, completed, total, ptsUs)
          }
        }
        @Suppress("UNCHECKED_CAST")
        val raw = com.sherpaonnx.video.VideoBufferService.createImageFromVideo(
          bufferId, sampling, uniform, fps, maxSide, times, cancelFlagAddr, progressCallback
        ) as? HashMap<String, Any>
        if (raw == null) {
          promise.reject("VIDEO_INTERNAL_ERROR", "null image-from-video result")
          return@execute
        }
        val err = raw["errorCode"] as? String
        if (!err.isNullOrEmpty()) {
          promise.reject(err, raw["errorMessage"] as? String ?: err)
          return@execute
        }
        promise.resolve(videoInfoToWritableMap(raw))
      } catch (e: Exception) {
        val msg = e.message ?: "image from video failed"
        val code = if (e is com.sherpaonnx.errors.NativeCodedException && e.code.regionMatches(0, "VIDEO_", 0, 6)) e.code else "VIDEO_INTERNAL_ERROR"
        promise.reject(code, msg, e)
      } finally {
        stopNativeCancelBridge(cancelChecker, operationId)
        nativeFreeCancelFlag(cancelFlagAddr)
        decodeCancelFlags.remove(operationId)
      }
    }
  }

  override fun probeImageFileContainer(source: ReadableMap, promise: Promise) {
    try {
      val handle = fileIOHelper.resolveSource(source)
      try {
        val bytes = readImageSourceBytes(handle)
        @Suppress("UNCHECKED_CAST")
        val raw = com.sherpaonnx.image.ImageBufferNative.nativeProbe(bytes)
          as? HashMap<String, Any>
        if (raw == null) {
          promise.reject("IMAGE_INTERNAL_ERROR", "null image probe result")
          return
        }
        val err = raw["errorCode"] as? String
        if (!err.isNullOrEmpty() && raw["ok"] != true) {
          promise.reject(err, raw["errorMessage"] as? String ?: err)
          return
        }
        val format = raw["inputFormatName"] as? String ?: ""
        val codec = raw["codecName"] as? String ?: format
        if (format.isBlank() || codec.isBlank()) {
          promise.reject("IMAGE_FORMAT_UNSUPPORTED", "unknown image format")
          return
        }
        val map = Arguments.createMap()
        map.putString("inputFormatName", format)
        map.putString("codecName", codec)
        map.putInt("codedWidth", (raw["codedWidth"] as? Number)?.toInt() ?: 0)
        map.putInt("codedHeight", (raw["codedHeight"] as? Number)?.toInt() ?: 0)
        android.util.Log.i(
          "SherpaOnnx:image",
          "probeContainer $format ${map.getInt("codedWidth")}x${map.getInt("codedHeight")}",
        )
        promise.resolve(map)
      } finally {
        try {
          handle.close()
        } catch (_: Exception) {
        }
      }
    } catch (e: com.sherpaonnx.fileio.FileIOException) {
      android.util.Log.w("SherpaOnnx:image", "probeImageFile fileio: ${e.message}")
      promise.reject(e.code, e.message, e)
    } catch (e: Exception) {
      val msg = e.message ?: "probeImageFileContainer failed"
      val code =
        if (e is com.sherpaonnx.errors.NativeCodedException && e.code.regionMatches(0, "IMAGE_", 0, 6)) e.code else "IMAGE_DECODE_FAILED"
      promise.reject(code, msg, e)
    }
  }

  override fun createOfflineImageBufferFromFiles(
    sources: ReadableArray,
    options: ReadableMap?,
    promise: Promise
  ) {
    // Reads and indexes every file: off the module queue, so other calls (and
    // cancelOfflineImageBufferCreate for this operation) answer meanwhile.
    decodeExecutor.execute { createOfflineImageBufferFromFilesOnWorker(sources, options, promise) }
  }

  private fun createOfflineImageBufferFromFilesOnWorker(
    sources: ReadableArray,
    options: ReadableMap?,
    promise: Promise
  ) {
    try {
      if (sources.size() == 0) {
        promise.reject("IMAGE_INVALID_ARGUMENT", "sources required")
        return
      }
      val paths = ArrayList<String>()
      val blobs = ArrayList<ByteArray>()
      var allFiles = true
      for (i in 0 until sources.size()) {
        val source = sources.getMap(i)
          ?: throw com.sherpaonnx.errors.NativeCodedException("IMAGE_INVALID_ARGUMENT", "source[$i] must be a FileSource map")
        val handle = fileIOHelper.resolveSource(source)
        try {
          when (handle) {
            is com.sherpaonnx.fileio.FileIOResolver.ReadHandle.FilePath ->
              paths.add(handle.file.absolutePath)
            else -> {
              allFiles = false
              blobs.add(readImageSourceBytes(handle))
            }
          }
        } finally {
          try {
            handle.close()
          } catch (_: Exception) {
          }
        }
      }
      val maxSide = if (options != null && options.hasKey("maxSide")) options.getInt("maxSide") else 4096
      val hotFrames = if (options != null && options.hasKey("hotFrames")) options.getInt("hotFrames") else 0
      val operationId = if (options != null && options.hasKey("operationId")) options.getString("operationId") else null
      val decodePolicy =
        if (options != null && options.hasKey("decodePolicy") && !options.isNull("decodePolicy")) {
          options.getString("decodePolicy")
        } else {
          null
        }
      val info = if (allFiles && paths.size == sources.size()) {
        com.sherpaonnx.image.ImageBufferService.createFromFiles(
          reactApplicationContext,
          paths,
          maxSide,
          hotFrames,
          operationId,
          decodePolicy,
        ) { done, total, phase -> emitImageProgress(operationId, done, total, phase) }
      } else {
        blobs.clear()
        for (i in 0 until sources.size()) {
          val source = sources.getMap(i)
            ?: throw com.sherpaonnx.errors.NativeCodedException("IMAGE_INVALID_ARGUMENT", "source[$i] must be a FileSource map")
          val handle = fileIOHelper.resolveSource(source)
          try {
            blobs.add(readImageSourceBytes(handle))
          } finally {
            try {
              handle.close()
            } catch (_: Exception) {
            }
          }
        }
        com.sherpaonnx.image.ImageBufferService.createFromBytesList(
          reactApplicationContext,
          blobs,
          maxSide,
          operationId,
          fileOrigin = true,
          hotFrames = hotFrames,
          decodePolicy = decodePolicy,
        ) { done, total, phase -> emitImageProgress(operationId, done, total, phase) }
      }
      promise.resolve(imageInfoToWritableMap(info))
    } catch (e: com.sherpaonnx.fileio.FileIOException) {
      promise.reject(e.code, e.message, e)
    } catch (e: Exception) {
      val msg = e.message ?: "createFromFiles failed"
      val code = if (e is com.sherpaonnx.errors.NativeCodedException && e.code.regionMatches(0, "IMAGE_", 0, 6)) e.code else "IMAGE_DECODE_FAILED"
      promise.reject(code, msg, e)
    }
  }

  private fun readImageSourceBytes(handle: com.sherpaonnx.fileio.FileIOResolver.ReadHandle): ByteArray {
    return when (handle) {
      is com.sherpaonnx.fileio.FileIOResolver.ReadHandle.FilePath ->
        handle.file.readBytes()
      is com.sherpaonnx.fileio.FileIOResolver.ReadHandle.FileDescriptor ->
        java.io.FileInputStream(handle.pfd.fileDescriptor).use { it.readBytes() }
      is com.sherpaonnx.fileio.FileIOResolver.ReadHandle.Stream ->
        handle.inputStream.readBytes()
    }
  }

  override fun createOfflineImageBufferFromBase64(
    base64List: ReadableArray,
    options: ReadableMap?,
    promise: Promise
  ) {
    try {
      val blobs = ArrayList<ByteArray>()
      for (i in 0 until base64List.size()) {
        val b64 = base64List.getString(i) ?: continue
        blobs.add(Base64.decode(b64, Base64.DEFAULT))
      }
      val maxSide = if (options != null && options.hasKey("maxSide")) options.getInt("maxSide") else 4096
      val hotFrames = if (options != null && options.hasKey("hotFrames")) options.getInt("hotFrames") else 0
      val operationId = if (options != null && options.hasKey("operationId")) options.getString("operationId") else null
      val decodePolicy =
        if (options != null && options.hasKey("decodePolicy") && !options.isNull("decodePolicy")) {
          options.getString("decodePolicy")
        } else {
          null
        }
      val info = com.sherpaonnx.image.ImageBufferService.createFromBytesList(
        reactApplicationContext,
        blobs,
        maxSide,
        operationId,
        fileOrigin = false,
        hotFrames = hotFrames,
        decodePolicy = decodePolicy,
      ) { done, total, phase -> emitImageProgress(operationId, done, total, phase) }
      promise.resolve(imageInfoToWritableMap(info))
    } catch (e: Exception) {
      val msg = e.message ?: "createFromBase64 failed"
      val code = if (e is com.sherpaonnx.errors.NativeCodedException && e.code.regionMatches(0, "IMAGE_", 0, 6)) e.code else "IMAGE_DECODE_FAILED"
      promise.reject(code, msg, e)
    }
  }

  override fun getOfflineImageBufferInfo(bufferId: String, promise: Promise) {
    try {
      com.sherpaonnx.image.ImageBufferService.ensureInitialized(reactApplicationContext)
      val info = com.sherpaonnx.image.ImageBufferService.getInfo(bufferId)
      if (info == null) {
        promise.reject("IMAGE_BUFFER_NOT_FOUND", "Image buffer not found: $bufferId")
        return
      }
      promise.resolve(imageInfoToWritableMap(info))
    } catch (e: Exception) {
      promise.reject("IMAGE_INTERNAL_ERROR", e.message, e)
    }
  }

  override fun getOfflineImageBufferFrameInfo(bufferId: String, frameIndex: Double, promise: Promise) {
    try {
      com.sherpaonnx.image.ImageBufferService.ensureInitialized(reactApplicationContext)
      val info = com.sherpaonnx.image.ImageBufferService.getFrameInfo(bufferId, frameIndex.toInt())
      if (info == null) {
        promise.reject("IMAGE_BUFFER_NOT_FOUND", "Frame not found: $bufferId[$frameIndex]")
        return
      }
      val m = Arguments.createMap()
      m.putInt("index", (info["index"] as? Number)?.toInt() ?: frameIndex.toInt())
      m.putInt("width", (info["width"] as? Number)?.toInt() ?: 0)
      m.putInt("height", (info["height"] as? Number)?.toInt() ?: 0)
      m.putDouble("byteSize", (info["byteSize"] as? Number)?.toDouble() ?: 0.0)
      m.putString("storageKind", info["storageKind"] as? String ?: "ram")
      (info["pageNumber"] as? Number)?.toInt()?.takeIf { it > 0 }?.let {
        m.putInt("pageNumber", it)
      }
      (info["dpi"] as? Number)?.toInt()?.takeIf { it > 0 }?.let {
        m.putInt("dpi", it)
      }
      (info["sectionIndex"] as? Number)?.toInt()?.takeIf { it >= 0 }?.let {
        m.putInt("sectionIndex", it)
      }
      (info["href"] as? String)?.takeIf { it.isNotEmpty() }?.let {
        m.putString("href", it)
      }
      (info["sourceVideoBufferId"] as? String)?.takeIf { it.isNotEmpty() }?.let { id ->
        m.putString("sourceVideoBufferId", id)
        (info["sourcePtsUs"] as? Number)?.toDouble()?.let { m.putDouble("sourcePtsUs", it) }
        (info["sourceFrameIndex"] as? Number)?.toDouble()?.let { m.putDouble("sourceFrameIndex", it) }
      }
      promise.resolve(m)
    } catch (e: Exception) {
      promise.reject("IMAGE_INTERNAL_ERROR", e.message, e)
    }
  }

  override fun ensureOfflineImageBufferFrame(
    bufferId: String,
    frameIndex: Double,
    promise: Promise,
  ) {
    decodeExecutor.execute {
      try {
        com.sherpaonnx.image.ImageBufferService.ensureInitialized(reactApplicationContext)
        val info =
          com.sherpaonnx.image.ImageBufferService.ensureFrame(bufferId, frameIndex.toInt())
        if (info == null) {
          promise.reject("IMAGE_INTERNAL_ERROR", "ensureFrame returned null")
          return@execute
        }
        val errCode = info["errorCode"] as? String
        if (!errCode.isNullOrEmpty()) {
          promise.reject(errCode, info["errorMessage"] as? String ?: "ensure frame failed")
          return@execute
        }
        val m = Arguments.createMap()
        m.putInt("index", (info["index"] as? Number)?.toInt() ?: frameIndex.toInt())
        m.putInt("width", (info["width"] as? Number)?.toInt() ?: 0)
        m.putInt("height", (info["height"] as? Number)?.toInt() ?: 0)
        m.putDouble("byteSize", (info["byteSize"] as? Number)?.toDouble() ?: 0.0)
        m.putString("storageKind", info["storageKind"] as? String ?: "ram")
        (info["pageNumber"] as? Number)?.toInt()?.takeIf { it > 0 }?.let {
          m.putInt("pageNumber", it)
        }
        (info["dpi"] as? Number)?.toInt()?.takeIf { it > 0 }?.let {
          m.putInt("dpi", it)
        }
        (info["sectionIndex"] as? Number)?.toInt()?.takeIf { it >= 0 }?.let {
          m.putInt("sectionIndex", it)
        }
        (info["href"] as? String)?.takeIf { it.isNotEmpty() }?.let {
          m.putString("href", it)
        }
        (info["sourceVideoBufferId"] as? String)?.takeIf { it.isNotEmpty() }?.let { id ->
          m.putString("sourceVideoBufferId", id)
          (info["sourcePtsUs"] as? Number)?.toDouble()?.let { m.putDouble("sourcePtsUs", it) }
          (info["sourceFrameIndex"] as? Number)?.toDouble()?.let { m.putDouble("sourceFrameIndex", it) }
        }
        promise.resolve(m)
      } catch (e: Exception) {
        promise.reject("IMAGE_INTERNAL_ERROR", e.message, e)
      }
    }
  }

  override fun releasePipelineImageBuffer(bufferId: String, promise: Promise) {
    try {
      com.sherpaonnx.image.ImageBufferService.ensureInitialized(reactApplicationContext)
      com.sherpaonnx.image.ImageBufferService.release(bufferId)
      promise.resolve(null)
    } catch (e: Exception) {
      promise.reject("IMAGE_INTERNAL_ERROR", e.message, e)
    }
  }

  override fun cancelOfflineImageBufferCreate(operationId: String, promise: Promise) {
    try {
      com.sherpaonnx.image.ImageBufferService.requestCancel(operationId)
      promise.resolve(null)
    } catch (e: Exception) {
      promise.reject("IMAGE_INTERNAL_ERROR", e.message, e)
    }
  }

  override fun exportOfflineImageBufferFrame(
    bufferId: String,
    frameIndex: Double,
    destination: ReadableMap,
    options: ReadableMap?,
    promise: Promise
  ) {
    decodeExecutor.execute {
      var dest: ResolvedDestination? = null
      var before: OutputSnapshot? = null
      try {
        com.sherpaonnx.image.ImageBufferService.ensureInitialized(reactApplicationContext)
        val format = (options?.getString("format") ?: "jpeg").lowercase()
        val quality = if (options != null && options.hasKey("quality") && !options.isNull("quality")) {
          options.getDouble("quality").toInt()
        } else {
          85
        }
        val maxSide = if (options != null && options.hasKey("maxSide") && !options.isNull("maxSide")) {
          options.getDouble("maxSide").toInt()
        } else {
          0
        }
        val encodePolicy =
          if (options != null && options.hasKey("encodePolicy") && !options.isNull("encodePolicy")) {
            options.getString("encodePolicy")
          } else {
            null
          }
        val ext = when (format) {
          "png" -> "png"
          "webp" -> "webp"
          "heic" -> "heic"
          else -> "jpg"
        }
        dest = resolveDestinationForSave(destination, ext)
        before = snapshotOutput(dest.outputPath)
        dest.prepareForOverwrite()
        val native = com.sherpaonnx.image.ImageBufferService.exportFrameToPath(
          bufferId,
          frameIndex.toInt(),
          dest.outputPath,
          format,
          quality,
          maxSide,
          encodePolicy,
        )
        val ok = native["ok"] as? Boolean ?: false
        if (!ok) {
          cleanupOutputFile(dest.outputPath, before)
          val code = native["errorCode"] as? String ?: "IMAGE_ENCODE_FAILED"
          val msg = native["errorMessage"] as? String ?: "encode failed"
          promise.reject(code, msg)
          return@execute
        }
        copyTmpToStreamIfNeeded(dest)
        val result = com.facebook.react.bridge.Arguments.createMap().apply {
          putString("outputKind", sanitizeOutputKind(dest))
          putString("outputPath", sanitizeResolvedOutputPath(dest))
          (native["codecProvider"] as? String)?.let { putString("codecProvider", it) }
          (native["codecTier"] as? String)?.let { putString("codecTier", it) }
          (native["codecOrigin"] as? String)?.let { putString("codecOrigin", it) }
        }
        promise.resolve(result)
      } catch (e: com.sherpaonnx.fileio.FileIOException) {
        cleanupOutputFile(dest?.outputPath, before)
        promise.reject(e.code, e.message, e)
      } catch (e: Exception) {
        cleanupOutputFile(dest?.outputPath, before)
        promise.reject("IMAGE_INTERNAL_ERROR", e.message, e)
      } finally {
        cleanupSaveDestination(dest)
      }
    }
  }

  override fun getOfflineTextBufferTextSlice(bufferId: String, utf16Start: Double, maxUtf16: Double, promise: Promise) {
    try {
      val entry = com.sherpaonnx.text.pipeline.TextPipelineRegistry.getOffline(bufferId)
      if (entry == null) {
        promise.reject(com.sherpaonnx.text.pipeline.TextErrorCodes.BUFFER_NOT_FOUND, "Offline text buffer not found: $bufferId")
        return
      }
      val s = utf16Start.toInt()
      val m = maxUtf16.toInt()
      if (s < 0 || m <= 0) {
        promise.reject(com.sherpaonnx.text.pipeline.TextErrorCodes.SLICE_INVALID, "Invalid slice args: start=$s, max=$m")
        return
      }
      if (m > com.sherpaonnx.text.pipeline.TextErrorCodes.TEXT_MAX_SLICE_COUNT) {
        promise.reject(com.sherpaonnx.text.pipeline.TextErrorCodes.SLICE_TOO_LARGE, "maxUtf16 $m exceeds max ${com.sherpaonnx.text.pipeline.TextErrorCodes.TEXT_MAX_SLICE_COUNT}")
        return
      }
      val slice =
        com.sherpaonnx.text.pipeline.TextBufferNative.nativeReadOfflineTextSlice(bufferId, s, m)
      promise.resolve(slice ?: "")
    } catch (e: Exception) {
      promise.reject(com.sherpaonnx.text.pipeline.TextErrorCodes.INTERNAL_ERROR, e.message, e)
    }
  }

  override fun getOfflineTextBufferTokensSlice(bufferId: String, start: Double, maxCount: Double, promise: Promise) {
    try {
      val entry = com.sherpaonnx.text.pipeline.TextPipelineRegistry.getOffline(bufferId)
      if (entry == null) {
        promise.reject(com.sherpaonnx.text.pipeline.TextErrorCodes.BUFFER_NOT_FOUND, "Offline text buffer not found: $bufferId")
        return
      }
      val s = start.toInt()
      val m = maxCount.toInt()
      if (s < 0 || m <= 0) {
        promise.reject(com.sherpaonnx.text.pipeline.TextErrorCodes.SLICE_INVALID, "Invalid slice args: start=$s, max=$m")
        return
      }
      if (m > com.sherpaonnx.text.pipeline.TextErrorCodes.TEXT_MAX_SLICE_COUNT) {
        promise.reject(com.sherpaonnx.text.pipeline.TextErrorCodes.SLICE_TOO_LARGE, "maxCount $m exceeds max ${com.sherpaonnx.text.pipeline.TextErrorCodes.TEXT_MAX_SLICE_COUNT}")
        return
      }
      val tokens = entry.tokens
      if (s >= tokens.size) {
        promise.resolve(Arguments.createArray())
        return
      }
      val end = minOf(s + m, tokens.size)
      val arr = Arguments.createArray()
      for (i in s until end) arr.pushString(tokens[i])
      promise.resolve(arr)
    } catch (e: Exception) {
      promise.reject(com.sherpaonnx.text.pipeline.TextErrorCodes.INTERNAL_ERROR, e.message, e)
    }
  }

  override fun getOfflineTextBufferTimestampsSlice(bufferId: String, start: Double, maxCount: Double, promise: Promise) {
    try {
      val entry = com.sherpaonnx.text.pipeline.TextPipelineRegistry.getOffline(bufferId)
      if (entry == null) {
        promise.reject(com.sherpaonnx.text.pipeline.TextErrorCodes.BUFFER_NOT_FOUND, "Offline text buffer not found: $bufferId")
        return
      }
      val s = start.toInt()
      val m = maxCount.toInt()
      if (s < 0 || m <= 0) {
        promise.reject(com.sherpaonnx.text.pipeline.TextErrorCodes.SLICE_INVALID, "Invalid slice args")
        return
      }
      if (m > com.sherpaonnx.text.pipeline.TextErrorCodes.TEXT_MAX_SLICE_COUNT) {
        promise.reject(com.sherpaonnx.text.pipeline.TextErrorCodes.SLICE_TOO_LARGE, "maxCount exceeds max")
        return
      }
      val timestamps = entry.timestampsUs
      if (s >= timestamps.size) {
        promise.resolve(Arguments.createArray())
        return
      }
      val end = minOf(s + m, timestamps.size)
      val arr = Arguments.createArray()
      for (i in s until end) arr.pushDouble(timestamps[i].toDouble())
      promise.resolve(arr)
    } catch (e: Exception) {
      promise.reject(com.sherpaonnx.text.pipeline.TextErrorCodes.INTERNAL_ERROR, e.message, e)
    }
  }

  override fun getOfflineTextBufferDurationsSlice(bufferId: String, start: Double, maxCount: Double, promise: Promise) {
    try {
      val entry = com.sherpaonnx.text.pipeline.TextPipelineRegistry.getOffline(bufferId)
      if (entry == null) {
        promise.reject(com.sherpaonnx.text.pipeline.TextErrorCodes.BUFFER_NOT_FOUND, "Offline text buffer not found: $bufferId")
        return
      }
      val s = start.toInt()
      val m = maxCount.toInt()
      if (s < 0 || m <= 0) {
        promise.reject(com.sherpaonnx.text.pipeline.TextErrorCodes.SLICE_INVALID, "Invalid slice args")
        return
      }
      if (m > com.sherpaonnx.text.pipeline.TextErrorCodes.TEXT_MAX_SLICE_COUNT) {
        promise.reject(com.sherpaonnx.text.pipeline.TextErrorCodes.SLICE_TOO_LARGE, "maxCount exceeds max")
        return
      }
      val durations = entry.durationsUs
      if (s >= durations.size) {
        promise.resolve(Arguments.createArray())
        return
      }
      val end = minOf(s + m, durations.size)
      val arr = Arguments.createArray()
      for (i in s until end) arr.pushDouble(durations[i].toDouble())
      promise.resolve(arr)
    } catch (e: Exception) {
      promise.reject(com.sherpaonnx.text.pipeline.TextErrorCodes.INTERNAL_ERROR, e.message, e)
    }
  }

  override fun getOfflineTextBufferSpatialSpansSlice(bufferId: String, start: Double, maxCount: Double, promise: Promise) {
    try {
      val entry = com.sherpaonnx.text.pipeline.TextPipelineRegistry.getOffline(bufferId)
      if (entry == null) {
        promise.reject(com.sherpaonnx.text.pipeline.TextErrorCodes.BUFFER_NOT_FOUND, "Offline text buffer not found: $bufferId")
        return
      }
      val s = start.toInt()
      val m = maxCount.toInt()
      if (s < 0 || m <= 0) {
        promise.reject(com.sherpaonnx.text.pipeline.TextErrorCodes.SLICE_INVALID, "Invalid slice args")
        return
      }
      if (m > com.sherpaonnx.text.pipeline.TextErrorCodes.TEXT_MAX_SLICE_COUNT) {
        promise.reject(com.sherpaonnx.text.pipeline.TextErrorCodes.SLICE_TOO_LARGE, "maxCount exceeds max")
        return
      }
      promise.resolve(entry.spatialSpansSlice(s, m))
    } catch (e: Exception) {
      promise.reject(com.sherpaonnx.text.pipeline.TextErrorCodes.INTERNAL_ERROR, e.message, e)
    }
  }

  override fun getOfflineTextBufferLang(bufferId: String, promise: Promise) {
    try {
      val entry = com.sherpaonnx.text.pipeline.TextPipelineRegistry.getOffline(bufferId)
      if (entry == null) {
        promise.reject(com.sherpaonnx.text.pipeline.TextErrorCodes.BUFFER_NOT_FOUND, "Offline text buffer not found: $bufferId")
        return
      }
      promise.resolve(entry.lang)
    } catch (e: Exception) {
      promise.reject(com.sherpaonnx.text.pipeline.TextErrorCodes.INTERNAL_ERROR, e.message, e)
    }
  }

  override fun getOfflineTextBufferEmotion(bufferId: String, promise: Promise) {
    try {
      val entry = com.sherpaonnx.text.pipeline.TextPipelineRegistry.getOffline(bufferId)
      if (entry == null) {
        promise.reject(com.sherpaonnx.text.pipeline.TextErrorCodes.BUFFER_NOT_FOUND, "Offline text buffer not found: $bufferId")
        return
      }
      promise.resolve(entry.emotion)
    } catch (e: Exception) {
      promise.reject(com.sherpaonnx.text.pipeline.TextErrorCodes.INTERNAL_ERROR, e.message, e)
    }
  }

  override fun getOfflineTextBufferEvent(bufferId: String, promise: Promise) {
    try {
      val entry = com.sherpaonnx.text.pipeline.TextPipelineRegistry.getOffline(bufferId)
      if (entry == null) {
        promise.reject(com.sherpaonnx.text.pipeline.TextErrorCodes.BUFFER_NOT_FOUND, "Offline text buffer not found: $bufferId")
        return
      }
      promise.resolve(entry.event)
    } catch (e: Exception) {
      promise.reject(com.sherpaonnx.text.pipeline.TextErrorCodes.INTERNAL_ERROR, e.message, e)
    }
  }

  override fun getLiveTextBufferPartialSlice(liveBufferId: String, utf16Start: Double, maxUtf16: Double, promise: Promise) {
    try {
      val entry = com.sherpaonnx.text.pipeline.TextPipelineRegistry.getLive(liveBufferId)
      if (entry == null) {
        promise.reject(com.sherpaonnx.text.pipeline.TextErrorCodes.BUFFER_NOT_FOUND, "Live text buffer not found: $liveBufferId")
        return
      }
      val s = utf16Start.toInt()
      val m = maxUtf16.toInt()
      if (s < 0 || m <= 0) {
        promise.reject(com.sherpaonnx.text.pipeline.TextErrorCodes.SLICE_INVALID, "Invalid slice args")
        return
      }
      val slice =
        com.sherpaonnx.text.pipeline.TextBufferNative.nativeSnapshotTextSlice(liveBufferId, s, m)
      promise.resolve(slice ?: "")
    } catch (e: Exception) {
      promise.reject(com.sherpaonnx.text.pipeline.TextErrorCodes.INTERNAL_ERROR, e.message, e)
    }
  }

  override fun setLiveTextBufferPartial(
    liveBufferId: String,
    text: String,
    promise: Promise,
  ) {
    try {
      val entry = com.sherpaonnx.text.pipeline.TextPipelineRegistry.getLive(liveBufferId)
      if (entry == null) {
        promise.reject(
          com.sherpaonnx.text.pipeline.TextErrorCodes.BUFFER_NOT_FOUND,
          "Live text buffer not found: $liveBufferId"
        )
        return
      }

      entry.writePartial(text)
      promise.resolve(null)
    } catch (e: com.sherpaonnx.text.pipeline.TextPipelineException) {
      promise.reject(e.code, e.message, e)
    } catch (e: Exception) {
      promise.reject(com.sherpaonnx.text.pipeline.TextErrorCodes.INTERNAL_ERROR, e.message, e)
    }
  }

  override fun appendLiveTextBufferPartial(
    liveBufferId: String,
    text: String,
    promise: Promise,
  ) {
    try {
      val entry = com.sherpaonnx.text.pipeline.TextPipelineRegistry.getLive(liveBufferId)
      if (entry == null) {
        promise.reject(
          com.sherpaonnx.text.pipeline.TextErrorCodes.BUFFER_NOT_FOUND,
          "Live text buffer not found: $liveBufferId"
        )
        return
      }

      entry.appendText(text)
      promise.resolve(null)
    } catch (e: com.sherpaonnx.text.pipeline.TextPipelineException) {
      promise.reject(e.code, e.message, e)
    } catch (e: Exception) {
      promise.reject(com.sherpaonnx.text.pipeline.TextErrorCodes.INTERNAL_ERROR, e.message, e)
    }
  }

  override fun appendLiveTextSegment(
    liveBufferId: String,
    text: String,
    tokens: ReadableArray?,
    timestampsUs: ReadableArray?,
    meta: ReadableMap?,
    promise: Promise
  ) {
    try {
      val entry = com.sherpaonnx.text.pipeline.TextPipelineRegistry.getLive(liveBufferId)
      if (entry == null) {
        promise.reject(com.sherpaonnx.text.pipeline.TextErrorCodes.BUFFER_NOT_FOUND, "Live text buffer not found: $liveBufferId")
        return
      }

      val tokenArray = if (tokens != null) {
        Array(tokens.size()) { i -> tokens.getString(i) ?: "" }
      } else {
        emptyArray()
      }

      val timestampArray = if (timestampsUs != null) {
        LongArray(timestampsUs.size()) { i -> Math.round(timestampsUs.getDouble(i)) }
      } else {
        longArrayOf()
      }

      val metaMap: Map<String, Any?>? = if (meta != null) {
        meta.toHashMap()
      } else {
        null
      }

      val segmentIndex = entry.commitSegment(
        text = text,
        tokens = tokenArray,
        timestampsUs = timestampArray,
        source = "append",
        meta = metaMap,
      )
      // Event emission is handled by the createLiveTextBuffer commit listener
      // (parity with iOS appendLiveTextSegment).

      val out = Arguments.createMap()
      out.putInt("segmentIndex", segmentIndex)
      promise.resolve(out)
    } catch (e: com.sherpaonnx.text.pipeline.TextPipelineException) {
      promise.reject(e.code, e.message, e)
    } catch (e: Exception) {
      promise.reject(com.sherpaonnx.text.pipeline.TextErrorCodes.INTERNAL_ERROR, e.message, e)
    }
  }

  override fun getLiveTextBufferSegments(
    liveBufferId: String,
    startIndex: Double,
    maxCount: Double,
    options: ReadableMap?,
    promise: Promise
  ) {
    try {
      val entry = com.sherpaonnx.text.pipeline.TextPipelineRegistry.getLive(liveBufferId)
      if (entry == null) {
        promise.reject(com.sherpaonnx.text.pipeline.TextErrorCodes.BUFFER_NOT_FOUND, "Live text buffer not found: $liveBufferId")
        return
      }

      val start = startIndex.toInt()
      val count = maxCount.toInt()
      if (start < 0 || count <= 0) {
        promise.reject(com.sherpaonnx.text.pipeline.TextErrorCodes.SLICE_INVALID, "Invalid slice args: start=$start, maxCount=$count")
        return
      }
      if (count > com.sherpaonnx.text.pipeline.TextErrorCodes.TEXT_MAX_SLICE_COUNT) {
        promise.reject(
          com.sherpaonnx.text.pipeline.TextErrorCodes.SLICE_TOO_LARGE,
          "maxCount $count exceeds max ${com.sherpaonnx.text.pipeline.TextErrorCodes.TEXT_MAX_SLICE_COUNT}"
        )
        return
      }

      val includeTokens = options?.hasKey("includeTokens") == true && options.getBoolean("includeTokens")
      val includeTimestamps = options?.hasKey("includeTimestamps") == true && options.getBoolean("includeTimestamps")
      val includeMeta = options?.hasKey("includeMeta") == true && options.getBoolean("includeMeta")

      val segments = entry.getSegments(start, count)
      val outSegments = Arguments.createArray()
      for (segment in segments) {
        val map = Arguments.createMap().apply {
          putString("text", segment.text)
          putString("source", segment.source)
          putInt("segmentIndex", segment.segmentIndex)
          if (includeTokens) {
            val tokenArr = Arguments.createArray()
            segment.tokens.forEach { tokenArr.pushString(it) }
            putArray("tokens", tokenArr)
          }
          if (includeTimestamps) {
            val tsArr = Arguments.createArray()
            segment.timestampsUs.forEach { tsArr.pushDouble(it.toDouble()) }
            putArray("timestampsUs", tsArr)
            segment.startTimeUs?.let { putDouble("startTimeUs", it.toDouble()) }
          }
          if (includeMeta && segment.meta != null) {
            com.sherpaonnx.text.pipeline.LiveTextJsonMeta.packMetaMap(segment.meta)?.let { metaMap ->
              putMap("meta", metaMap)
            }
          }
        }
        outSegments.pushMap(map)
      }

      val out = Arguments.createMap()
      out.putArray("segments", outSegments)
      promise.resolve(out)
    } catch (e: Exception) {
      promise.reject(com.sherpaonnx.text.pipeline.TextErrorCodes.INTERNAL_ERROR, e.message, e)
    }
  }

  override fun getLiveTextBufferSegmentCount(liveBufferId: String, promise: Promise) {
    try {
      val entry = com.sherpaonnx.text.pipeline.TextPipelineRegistry.getLive(liveBufferId)
      if (entry == null) {
        promise.reject(com.sherpaonnx.text.pipeline.TextErrorCodes.BUFFER_NOT_FOUND, "Live text buffer not found: $liveBufferId")
        return
      }
      promise.resolve(entry.segmentCount)
    } catch (e: Exception) {
      promise.reject(com.sherpaonnx.text.pipeline.TextErrorCodes.INTERNAL_ERROR, e.message, e)
    }
  }

  override fun attachSegmentationEngine(
    bufferId: String,
    domain: String,
    policy: ReadableMap,
    promise: Promise,
  ) {
    try {
      val policyMap = policy.toHashMap() as Map<String, Any?>
      val info = com.sherpaonnx.segment.engine.SegmentationEngineRegistry.attachEngine(
        bufferId = bufferId,
        domainRaw = domain,
        rawPolicy = policyMap,
      )
      promise.resolve(segmentationEngineInfoToWritableMap(info))
    } catch (t: Throwable) {
      com.sherpaonnx.segment.engine.SegmentationEngineRegistry.reject(
        promise,
        t,
        com.sherpaonnx.segment.pipeline.SegmentErrorCodes.INTERNAL_ERROR,
      )
    }
  }

  override fun detachSegmentationEngine(
    engineId: String,
    flushFinal: Boolean?,
    promise: Promise,
  ) {
    try {
      com.sherpaonnx.segment.engine.SegmentationEngineRegistry.detachEngine(
        engineId = engineId,
        flushFinal = flushFinal == true,
      )
      promise.resolve(null)
    } catch (t: Throwable) {
      val (code, message) =
        com.sherpaonnx.segment.engine.SegmentationEngineRegistry.toError(
          throwable = t,
          fallbackCode = com.sherpaonnx.segment.pipeline.SegmentErrorCodes.INTERNAL_ERROR,
        )
      promise.reject(code, message, t)
    }
  }

  override fun getSegmentationEngineInfo(engineId: String, promise: Promise) {
    try {
      val info =
        com.sherpaonnx.segment.engine.SegmentationEngineRegistry.getEngineInfo(engineId)
      promise.resolve(segmentationEngineInfoToWritableMap(info))
    } catch (t: Throwable) {
      val (code, message) =
        com.sherpaonnx.segment.engine.SegmentationEngineRegistry.toError(
          throwable = t,
          fallbackCode = com.sherpaonnx.segment.pipeline.SegmentErrorCodes.INTERNAL_ERROR,
        )
      promise.reject(code, message, t)
    }
  }

  override fun segmentOfflineBuffer(
    bufferId: String,
    domain: String,
    policy: ReadableMap,
    promise: Promise,
  ) {
    try {
      val policyMap = policy.toHashMap() as Map<String, Any?>
      val result = com.sherpaonnx.segment.engine.SegmentationEngineRegistry.segmentOfflineBuffer(
        bufferId = bufferId,
        domainRaw = domain,
        rawPolicy = policyMap,
      )

      val out = Arguments.createMap()
      val resultBufferId = result["bufferId"] as? String ?: bufferId
      out.putString("bufferId", resultBufferId)
      out.putString("kind", result["kind"] as? String ?: "offlineSegmentBuffer")
      out.putString("state", result["state"] as? String ?: "immutable")
      (result["segmentCount"] as? Number)?.let { out.putInt("segmentCount", it.toInt()) }
      (result["sourceAudioBufferId"] as? String)?.let { out.putString("sourceAudioBufferId", it) }
      @Suppress("UNCHECKED_CAST")
      val textSegments = result["segments"] as? List<Map<String, Any?>>
      if (!textSegments.isNullOrEmpty()) {
        val arr = Arguments.createArray()
        textSegments.forEach { segment ->
          val s = Arguments.createMap()
          s.putString("segmentId", segment["segmentId"] as? String ?: "")
          s.putInt("startOffset", (segment["startOffset"] as? Number)?.toInt() ?: 0)
          s.putInt("endOffset", (segment["endOffset"] as? Number)?.toInt() ?: 0)
          s.putString("reason", segment["reason"] as? String ?: "manual_commit")
          s.putString("source", segment["source"] as? String ?: "manual")
          s.putString("text", segment["text"] as? String ?: "")
          arr.pushMap(s)
        }
        out.putArray("segments", arr)
      }
      promise.resolve(out)
    } catch (t: Throwable) {
      com.sherpaonnx.segment.engine.SegmentationEngineRegistry.reject(
        promise,
        t,
        com.sherpaonnx.segment.pipeline.SegmentErrorCodes.INTERNAL_ERROR,
      )
    }
  }

  private fun segmentationEngineInfoToWritableMap(
    info: com.sherpaonnx.segment.engine.SegmentationEngineInfoSnapshot,
  ): com.facebook.react.bridge.WritableMap {
    val out = Arguments.createMap()
    out.putString("engineId", info.engineId)
    out.putString("attachedBufferId", info.attachedBufferId)
    out.putString(
      "domain",
      if (info.domain == com.sherpaonnx.segment.engine.EngineDomain.TEXT) {
        "text"
      } else {
        "speech"
      }
    )
    out.putString(
      "state",
      when (info.state) {
        com.sherpaonnx.segment.engine.EngineState.ACTIVE -> "active"
        com.sherpaonnx.segment.engine.EngineState.DETACHED,
        com.sherpaonnx.segment.engine.EngineState.RELEASED -> "detached"
      }
    )
    out.putInt("totalSegmentsCommitted", info.totalSegmentsCommitted)
    info.lastSegmentId?.let { out.putString("lastSegmentId", it) }
    info.segmentBufferId?.let { out.putString("segmentBufferId", it) }

    val policy = Arguments.createMap()
    policy.putString("evaluator", info.policy.evaluator)
    policy.putInt("maxLengthChars", info.policy.maxLengthChars)
    policy.putBoolean("sentenceBoundary", info.policy.sentenceBoundary)
    info.policy.sentenceBoundaryChars?.takeIf { it.isNotEmpty() }?.let { chars ->
      val arr = Arguments.createArray()
      for (s in chars) {
        arr.pushString(s)
      }
      policy.putArray("sentenceBoundaryChars", arr)
    }
    policy.putInt("silenceThresholdMs", info.policy.silenceThresholdMs)
    policy.putDouble("energyThresholdDb", info.policy.energyThresholdDb)
    policy.putInt("minSegmentMs", info.policy.minSegmentMs)
    policy.putInt("maxSegmentMs", info.policy.maxSegmentMs)
    policy.putInt("hangoverMs", info.policy.hangoverMs)
    policy.putInt("checkpointIntervalMs", info.policy.checkpointIntervalMs)
    info.policy.modelPath?.let { onnxPath ->
      val modelPathMap = Arguments.createMap()
      modelPathMap.putString("kind", "fs")
      modelPathMap.putString("path", onnxPath)
      policy.putMap("modelPath", modelPathMap)
    }
    info.policy.vadThreshold?.let { policy.putDouble("vadThreshold", it) }
    info.policy.vadMinSpeechMs?.let { policy.putInt("vadMinSpeechMs", it) }
    info.policy.vadMinSilenceMs?.let { policy.putInt("vadMinSilenceMs", it) }
    out.putMap("policy", policy)

    return out
  }

  /** Matches C SEG_TM_MAX_PAGE_COUNT / TS SEGMENT_TM_MAX_PAGE_COUNT. */
  private val SEGMENT_TM_MAX_PAGE_COUNT = 4096

  private fun clampTmPageCount(requested: Int): Int {
    if (requested <= 0) return 0
    return minOf(requested, SEGMENT_TM_MAX_PAGE_COUNT)
  }

  private fun segmentJsonObjectToWritableMapWithAnnotation(
    obj: JSONObject,
  ): com.facebook.react.bridge.WritableMap {
    val out = Arguments.createMap()
    val id = obj.optString("id")
    out.putString("id", id)
    out.putString("kind", obj.optString("kind", "speech"))
    out.putString("sourceAudioBufferId", obj.optString("sourceAudioBufferId"))
    out.putInt("startSample", obj.optInt("startSample"))
    out.putInt("endSample", obj.optInt("endSample"))
    out.putInt("sampleRate", obj.optInt("sampleRate"))
    out.putDouble("durationUs", obj.optLong("durationUs").toDouble())
    if (obj.has("confidence")) out.putDouble("confidence", obj.optDouble("confidence"))

    val annotation =
      com.sherpaonnx.segment.engine.SegmentationEngineRegistry.peekSegmentAnnotation(id)
    annotation?.let {
      out.putString("reason", it.reason)
      out.putString("source", it.source)
      out.putDouble("createdAtMs", it.createdAtMs.toDouble())
    }

    val payloadObj = obj.optJSONObject("payload")
    if (payloadObj != null) {
      try {
        out.putMap(
          "payload",
          com.sherpaonnx.segment.pipeline.JsonToReactUtils.jsonObjectToWritableMap(payloadObj),
        )
      } catch (_: Exception) {
      }
    }

    return out
  }

  private fun segmentSliceJsonToWritableArrayWithAnnotation(
    sliceJson: String?,
  ): com.facebook.react.bridge.WritableArray {
    val arr = Arguments.createArray()
    if (sliceJson.isNullOrEmpty()) return arr
    val root = JSONObject(sliceJson)
    val segments = root.optJSONArray("segments") ?: return arr
    for (i in 0 until segments.length()) {
      val obj = segments.optJSONObject(i) ?: continue
      arr.pushMap(segmentJsonObjectToWritableMapWithAnnotation(obj))
    }
    return arr
  }

  // ==================== Pipeline Segment Buffers ====================

  override fun createLiveSegmentBuffer(options: ReadableMap, promise: Promise) {
    try {
      val sourceAudioBufferId =
        if (options.hasKey("sourceAudioBufferId") && !options.isNull("sourceAudioBufferId")) {
          options.getString("sourceAudioBufferId")
        } else {
          null
        }
      val maxSegments =
        if (options.hasKey("maxSegments") && !options.isNull("maxSegments")) {
          options.getDouble("maxSegments").toInt()
        } else {
          4096
        }
      val spoolingMode = if (options.hasKey("spoolingMode") && !options.isNull("spoolingMode")) {
        options.getString("spoolingMode")
      } else {
        "on"
      }
      val spoolingPath = if (options.hasKey("spoolingPath") && !options.isNull("spoolingPath")) {
        options.getString("spoolingPath")
      } else {
        null
      }
      val spoolingTemporary =
        if (options.hasKey("spoolingTemporary") && !options.isNull("spoolingTemporary")) {
          options.getBoolean("spoolingTemporary")
        } else {
          null
        }
      val spoolingThresholdBytes =
        if (options.hasKey("spoolingThresholdBytes") && !options.isNull("spoolingThresholdBytes")) {
          options.getDouble("spoolingThresholdBytes").toLong()
        } else {
          null
        }
      val emitSegmentAppendedEvents =
        if (options.hasKey("emitSegmentAppendedEvents") && !options.isNull("emitSegmentAppendedEvents")) {
          options.getBoolean("emitSegmentAppendedEvents")
        } else {
          false
        }
      val segmentEventMinIntervalMs =
        if (options.hasKey("segmentEventMinIntervalMs") && !options.isNull("segmentEventMinIntervalMs")) {
          options.getDouble("segmentEventMinIntervalMs").toLong()
        } else {
          0L
        }
      val entry = com.sherpaonnx.segment.pipeline.SegmentPipelineRegistry.createLive(
        sourceAudioBufferId = sourceAudioBufferId,
        maxSegments = maxSegments,
        spoolingModeRaw = spoolingMode,
        spoolingPath = spoolingPath,
        spoolingTemporary = spoolingTemporary,
        spoolingThresholdBytes = spoolingThresholdBytes,
        emitSegmentAppendedEvents = emitSegmentAppendedEvents,
        segmentEventMinIntervalMs = segmentEventMinIntervalMs
      )
      promise.resolve(entry.toWritableMap())
    } catch (e: com.sherpaonnx.segment.pipeline.SegmentPipelineException) {
      promise.reject(e.code, e.message, e)
    } catch (e: Exception) {
      promise.reject(com.sherpaonnx.segment.pipeline.SegmentErrorCodes.INTERNAL_ERROR, e.message, e)
    }
  }

  override fun createEmptyOfflineSegmentBuffer(options: ReadableMap?, promise: Promise) {
    try {
      val sourceAudioBufferId =
        if (options != null && options.hasKey("sourceAudioBufferId") && !options.isNull("sourceAudioBufferId")) {
          options.getString("sourceAudioBufferId")
        } else {
          null
        }
      val entry = com.sherpaonnx.segment.pipeline.SegmentPipelineRegistry.createEmptyOffline(sourceAudioBufferId)
      promise.resolve(entry.toWritableMap())
    } catch (e: com.sherpaonnx.segment.pipeline.SegmentPipelineException) {
      promise.reject(e.code, e.message, e)
    } catch (e: Exception) {
      promise.reject(com.sherpaonnx.segment.pipeline.SegmentErrorCodes.INTERNAL_ERROR, e.message, e)
    }
  }

  private fun validateStrictSpeechPayload(payload: ReadableMap?) {
    if (payload == null) {
      throw com.sherpaonnx.segment.pipeline.SegmentPipelineException(
        com.sherpaonnx.segment.pipeline.SegmentErrorCodes.INVALID_ARGUMENT,
        "speech payload is required and must include source"
      )
    }
    if (!payload.hasKey("source") || payload.isNull("source")) {
      throw com.sherpaonnx.segment.pipeline.SegmentPipelineException(
        com.sherpaonnx.segment.pipeline.SegmentErrorCodes.INVALID_ARGUMENT,
        "speech payload.source must be one of vad, stt, tts, sid, pyannote, languageId, audioTagging, manual"
      )
    }
    val source = payload.getString("source")?.trim() ?: ""
    val allowedKeys = when (source) {
      "vad" -> setOf("source", "engine", "decision", "score", "__annotationReason", "__annotationSource", "__annotationCreatedAtMs")
      "stt" -> setOf("source", "transcript", "tokenCount", "isFinal", "__annotationReason", "__annotationSource", "__annotationCreatedAtMs")
      "tts" -> setOf("source", "text", "chunkIndex", "isFinalChunk", "__annotationReason", "__annotationSource", "__annotationCreatedAtMs")
      "sid" -> setOf("source", "speakerName", "__annotationReason", "__annotationSource", "__annotationCreatedAtMs")
      "pyannote" -> setOf("source", "__annotationReason", "__annotationSource", "__annotationCreatedAtMs")
      "languageId" -> setOf("source", "lang", "confidence", "__annotationReason", "__annotationSource", "__annotationCreatedAtMs")
      "audioTagging" -> setOf("source", "primaryName", "events", "__annotationReason", "__annotationSource", "__annotationCreatedAtMs")
      "manual" -> setOf("source", "__annotationReason", "__annotationSource", "__annotationCreatedAtMs")
      else -> throw com.sherpaonnx.segment.pipeline.SegmentPipelineException(
        com.sherpaonnx.segment.pipeline.SegmentErrorCodes.INVALID_ARGUMENT,
        "speech payload.source must be one of vad, stt, tts, sid, pyannote, languageId, audioTagging, manual"
      )
    }

    val itr = payload.keySetIterator()
    while (itr.hasNextKey()) {
      val key = itr.nextKey()
      if (!allowedKeys.contains(key)) {
        throw com.sherpaonnx.segment.pipeline.SegmentPipelineException(
          com.sherpaonnx.segment.pipeline.SegmentErrorCodes.INVALID_ARGUMENT,
          "speech payload.$key is not allowed for source=$source"
        )
      }
    }

    when (source) {
      "vad" -> {
        if (payload.hasKey("engine") && !payload.isNull("engine")) {
          val engine = payload.getString("engine")
          if (engine != "vad") {
            throw com.sherpaonnx.segment.pipeline.SegmentPipelineException(
              com.sherpaonnx.segment.pipeline.SegmentErrorCodes.INVALID_ARGUMENT,
              "speech payload.engine must be vad"
            )
          }
        }
        if (payload.hasKey("decision") && !payload.isNull("decision")) {
          val decision = payload.getString("decision")
          if (decision != "model") {
            throw com.sherpaonnx.segment.pipeline.SegmentPipelineException(
              com.sherpaonnx.segment.pipeline.SegmentErrorCodes.INVALID_ARGUMENT,
              "speech payload.decision must be model"
            )
          }
        }
      }
      "sid" -> {
        if (!payload.hasKey("speakerName")) {
          throw com.sherpaonnx.segment.pipeline.SegmentPipelineException(
            com.sherpaonnx.segment.pipeline.SegmentErrorCodes.INVALID_ARGUMENT,
            "speech payload.speakerName is required for source=sid (string or null)"
          )
        }
        if (!payload.isNull("speakerName")) {
          try {
            payload.getString("speakerName")
          } catch (_: Exception) {
            throw com.sherpaonnx.segment.pipeline.SegmentPipelineException(
              com.sherpaonnx.segment.pipeline.SegmentErrorCodes.INVALID_ARGUMENT,
              "speech payload.speakerName must be a string or null"
            )
          }
        }
      }
      "languageId" -> {
        if (!payload.hasKey("lang") || payload.isNull("lang")) {
          throw com.sherpaonnx.segment.pipeline.SegmentPipelineException(
            com.sherpaonnx.segment.pipeline.SegmentErrorCodes.INVALID_ARGUMENT,
            "speech payload.lang is required for source=languageId (non-empty string)"
          )
        }
        val lang = try {
          payload.getString("lang")?.trim().orEmpty()
        } catch (_: Exception) {
          throw com.sherpaonnx.segment.pipeline.SegmentPipelineException(
            com.sherpaonnx.segment.pipeline.SegmentErrorCodes.INVALID_ARGUMENT,
            "speech payload.lang must be a non-empty string"
          )
        }
        if (lang.isEmpty()) {
          throw com.sherpaonnx.segment.pipeline.SegmentPipelineException(
            com.sherpaonnx.segment.pipeline.SegmentErrorCodes.INVALID_ARGUMENT,
            "speech payload.lang is required for source=languageId (non-empty string)"
          )
        }
        if (payload.hasKey("confidence") && !payload.isNull("confidence")) {
          try {
            val confidence = payload.getDouble("confidence")
            if (!confidence.isFinite()) {
              throw com.sherpaonnx.segment.pipeline.SegmentPipelineException(
                com.sherpaonnx.segment.pipeline.SegmentErrorCodes.INVALID_ARGUMENT,
                "speech payload.confidence must be a finite number when provided"
              )
            }
          } catch (e: com.sherpaonnx.segment.pipeline.SegmentPipelineException) {
            throw e
          } catch (_: Exception) {
            throw com.sherpaonnx.segment.pipeline.SegmentPipelineException(
              com.sherpaonnx.segment.pipeline.SegmentErrorCodes.INVALID_ARGUMENT,
              "speech payload.confidence must be a finite number when provided"
            )
          }
        }
      }
      "audioTagging" -> {
        if (payload.hasKey("primaryName") && !payload.isNull("primaryName")) {
          try {
            payload.getString("primaryName")
          } catch (_: Exception) {
            throw com.sherpaonnx.segment.pipeline.SegmentPipelineException(
              com.sherpaonnx.segment.pipeline.SegmentErrorCodes.INVALID_ARGUMENT,
              "speech payload.primaryName must be a string when provided",
            )
          }
        }
        if (payload.hasKey("events") && !payload.isNull("events")) {
          try {
            payload.getArray("events")
              ?: throw com.sherpaonnx.segment.pipeline.SegmentPipelineException(
                com.sherpaonnx.segment.pipeline.SegmentErrorCodes.INVALID_ARGUMENT,
                "speech payload.events must be an array when provided",
              )
          } catch (e: com.sherpaonnx.segment.pipeline.SegmentPipelineException) {
            throw e
          } catch (_: Exception) {
            throw com.sherpaonnx.segment.pipeline.SegmentPipelineException(
              com.sherpaonnx.segment.pipeline.SegmentErrorCodes.INVALID_ARGUMENT,
              "speech payload.events must be an array when provided",
            )
          }
        }
      }
      "stt", "tts", "pyannote", "manual" -> Unit
    }
  }

  override fun appendLiveSegment(
    liveBufferId: String,
    kind: String,
    sourceAudioBufferId: String,
    startSample: Double,
    endSample: Double,
    sampleRate: Double,
    durationUs: Double?,
    confidence: Double?,
    payload: ReadableMap?,
    promise: Promise
  ) {
    try {
      val normalizedKind = kind.trim().ifEmpty { "speech" }
      if (
        normalizedKind != "speech" &&
          normalizedKind != "alignment" &&
          normalizedKind != "diarization"
      ) {
        promise.reject(
          com.sherpaonnx.segment.pipeline.SegmentErrorCodes.INVALID_ARGUMENT,
          "kind must be one of speech, alignment, or diarization"
        )
        return
      }
      if (normalizedKind == "speech") {
        validateStrictSpeechPayload(payload)
      }
      val entry = com.sherpaonnx.segment.pipeline.SegmentPipelineRegistry.getLive(liveBufferId)
      if (entry == null) {
        promise.reject(com.sherpaonnx.segment.pipeline.SegmentErrorCodes.BUFFER_NOT_FOUND, "Live segment buffer not found: $liveBufferId")
        return
      }
      val result = entry.appendSegment(
        kind = normalizedKind,
        sourceAudioBufferId = sourceAudioBufferId,
        startSample = startSample.toInt(),
        endSample = endSample.toInt(),
        sampleRate = sampleRate.toInt(),
        durationUs = durationUs?.let { Math.round(it) },
        confidence = confidence,
        payloadJson = payload?.toHashMap()?.let { org.json.JSONObject(it as Map<*, *>).toString() },
        annotationReason = if (payload != null && payload.hasKey("__annotationReason")) payload.getString("__annotationReason") else null,
        annotationSource = if (payload != null && payload.hasKey("__annotationSource")) payload.getString("__annotationSource") else null,
        annotationCreatedAtMs = if (payload != null && payload.hasKey("__annotationCreatedAtMs") && !payload.isNull("__annotationCreatedAtMs")) payload.getDouble("__annotationCreatedAtMs").toLong() else null
      )
      val out = Arguments.createMap()
      out.putString("segmentId", result.first)
      out.putInt("segmentIndex", result.second)
      promise.resolve(out)
    } catch (e: com.sherpaonnx.segment.pipeline.SegmentPipelineException) {
      promise.reject(e.code, e.message, e)
    } catch (e: Exception) {
      promise.reject(com.sherpaonnx.segment.pipeline.SegmentErrorCodes.INTERNAL_ERROR, e.message, e)
    }
  }

  override fun finalizeLiveSegmentBuffer(liveBufferId: String, promise: Promise) {
    try {
      val entry = com.sherpaonnx.segment.pipeline.SegmentPipelineRegistry.getLive(liveBufferId)
      if (entry == null) {
        promise.reject(com.sherpaonnx.segment.pipeline.SegmentErrorCodes.BUFFER_NOT_FOUND, "Live segment buffer not found: $liveBufferId")
        return
      }
      entry.finalize_()
      promise.resolve(null)
    } catch (e: com.sherpaonnx.segment.pipeline.SegmentPipelineException) {
      promise.reject(e.code, e.message, e)
    } catch (e: Exception) {
      promise.reject(com.sherpaonnx.segment.pipeline.SegmentErrorCodes.INTERNAL_ERROR, e.message, e)
    }
  }

  override fun createOfflineSegmentBufferFromLive(liveBufferId: String, mode: String?, promise: Promise) {
    try {
      val entry = com.sherpaonnx.segment.pipeline.SegmentPipelineRegistry.createOfflineFromLive(
        liveBufferId,
        mode ?: "fullIfSpooled"
      )
      promise.resolve(entry.toWritableMap())
    } catch (e: com.sherpaonnx.segment.pipeline.SegmentPipelineException) {
      promise.reject(e.code, e.message, e)
    } catch (e: Exception) {
      promise.reject(com.sherpaonnx.segment.pipeline.SegmentErrorCodes.INTERNAL_ERROR, e.message, e)
    }
  }

  override fun populateOfflineSegmentBufferIfEmpty(
    targetBufferId: String,
    liveBufferId: String,
    mode: String?,
    promise: Promise
  ) {
    try {
      com.sherpaonnx.segment.pipeline.SegmentPipelineRegistry.populateOfflineFromLiveIfEmpty(
        targetBufferId,
        liveBufferId,
        mode ?: "fullIfSpooled"
      )
      promise.resolve(null)
    } catch (e: com.sherpaonnx.segment.pipeline.SegmentPipelineException) {
      promise.reject(e.code, e.message, e)
    } catch (e: Exception) {
      promise.reject(com.sherpaonnx.segment.pipeline.SegmentErrorCodes.INTERNAL_ERROR, e.message, e)
    }
  }

  override fun getPipelineSegmentBufferInfo(bufferId: String, promise: Promise) {
    try {
      val offline = com.sherpaonnx.segment.pipeline.SegmentPipelineRegistry.getOffline(bufferId)
      if (offline != null) {
        promise.resolve(offline.toWritableMap())
        return
      }
      val live = com.sherpaonnx.segment.pipeline.SegmentPipelineRegistry.getLive(bufferId)
      if (live != null) {
        promise.resolve(live.toWritableMap())
        return
      }
      promise.reject(com.sherpaonnx.segment.pipeline.SegmentErrorCodes.BUFFER_NOT_FOUND, "Segment buffer not found: $bufferId")
    } catch (e: Exception) {
      promise.reject(com.sherpaonnx.segment.pipeline.SegmentErrorCodes.INTERNAL_ERROR, e.message, e)
    }
  }

  override fun getOfflineSegmentBufferSegments(
    bufferId: String,
    start: Double?,
    maxCount: Double?,
    promise: Promise
  ) {
    try {
      if (!com.sherpaonnx.segment.pipeline.SegmentBufferNative.nativeIsOffline(bufferId)) {
        promise.reject(com.sherpaonnx.segment.pipeline.SegmentErrorCodes.BUFFER_NOT_FOUND, "Offline segment buffer not found: $bufferId")
        return
      }
      val from = start?.toInt() ?: 0
      val requested = maxCount?.toInt() ?: SEGMENT_TM_MAX_PAGE_COUNT
      if (from < 0 || requested < 0) {
        promise.reject(
          com.sherpaonnx.segment.pipeline.SegmentErrorCodes.SLICE_INVALID,
          "Invalid segment slice range start=$from maxCount=$requested",
        )
        return
      }
      val count = clampTmPageCount(requested)
      val json =
        com.sherpaonnx.segment.pipeline.SegmentBufferNative.nativeOfflineSegmentsSlice(
          bufferId,
          from,
          count,
        )
      val out = Arguments.createMap()
      out.putArray("segments", segmentSliceJsonToWritableArrayWithAnnotation(json))
      promise.resolve(out)
    } catch (e: com.sherpaonnx.segment.pipeline.SegmentPipelineException) {
      promise.reject(e.code, e.message, e)
    } catch (e: Exception) {
      promise.reject(com.sherpaonnx.segment.pipeline.SegmentErrorCodes.INTERNAL_ERROR, e.message, e)
    }
  }

  override fun getLiveSegmentBufferSegments(
    liveBufferId: String,
    startIndex: Double,
    maxCount: Double,
    promise: Promise
  ) {
    try {
      if (!com.sherpaonnx.segment.pipeline.SegmentBufferNative.nativeIsLive(liveBufferId)) {
        promise.reject(com.sherpaonnx.segment.pipeline.SegmentErrorCodes.BUFFER_NOT_FOUND, "Live segment buffer not found: $liveBufferId")
        return
      }
      val from = startIndex.toInt()
      val requested = maxCount.toInt()
      if (from < 0 || requested < 0) {
        promise.reject(
          com.sherpaonnx.segment.pipeline.SegmentErrorCodes.SLICE_INVALID,
          "Invalid segment slice range start=$from maxCount=$requested",
        )
        return
      }
      val count = clampTmPageCount(requested)
      val json =
        com.sherpaonnx.segment.pipeline.SegmentBufferNative.nativeLiveSegmentsSlice(
          liveBufferId,
          from,
          count,
        )
      val out = Arguments.createMap()
      out.putArray("segments", segmentSliceJsonToWritableArrayWithAnnotation(json))
      promise.resolve(out)
    } catch (e: com.sherpaonnx.segment.pipeline.SegmentPipelineException) {
      promise.reject(e.code, e.message, e)
    } catch (e: Exception) {
      promise.reject(com.sherpaonnx.segment.pipeline.SegmentErrorCodes.INTERNAL_ERROR, e.message, e)
    }
  }

  override fun getLiveSegmentBufferSegmentCount(liveBufferId: String, promise: Promise) {
    try {
      val entry = com.sherpaonnx.segment.pipeline.SegmentPipelineRegistry.getLive(liveBufferId)
      if (entry == null) {
        promise.reject(com.sherpaonnx.segment.pipeline.SegmentErrorCodes.BUFFER_NOT_FOUND, "Live segment buffer not found: $liveBufferId")
        return
      }
      promise.resolve(entry.segmentCount())
    } catch (e: Exception) {
      promise.reject(com.sherpaonnx.segment.pipeline.SegmentErrorCodes.INTERNAL_ERROR, e.message, e)
    }
  }

  override fun releasePipelineSegmentBuffer(bufferId: String, promise: Promise) {
    try {
      com.sherpaonnx.segment.pipeline.SegmentPipelineRegistry.release(bufferId)
      promise.resolve(null)
    } catch (e: Exception) {
      promise.reject(com.sherpaonnx.segment.pipeline.SegmentErrorCodes.INTERNAL_ERROR, e.message, e)
    }
  }

  private fun segmentLinkTypeRaw(
    type: com.sherpaonnx.segment.core.SegmentLinkType
  ): String = type.name.lowercase()

  private fun segmentLinkToWritableMap(
    link: com.sherpaonnx.segment.core.SegmentLink
  ): com.facebook.react.bridge.WritableMap {
    val out = Arguments.createMap()
    out.putString("linkId", link.linkId)
    out.putString("textSegmentId", link.textSegmentId)
    out.putString("speechSegmentId", link.speechSegmentId)
    out.putString("linkType", segmentLinkTypeRaw(link.linkType))
    link.confidence?.let { out.putDouble("confidence", it.toDouble()) }
    link.metaJson?.let { rawMeta ->
      try {
        val json = JSONObject(rawMeta)
        val meta = com.sherpaonnx.segment.pipeline.JsonToReactUtils.jsonObjectToWritableMap(json)
        out.putMap("meta", meta)
      } catch (_: Exception) {
        // Ignore malformed meta JSON.
      }
    }
    return out
  }

  override fun createSegmentLinkMap(options: ReadableMap?, promise: Promise) {
    try {
      val textBufferId =
        if (options != null && options.hasKey("textBufferId") && !options.isNull("textBufferId")) {
          options.getString("textBufferId")
        } else {
          null
        }
      val audioBufferId =
        if (options != null && options.hasKey("audioBufferId") && !options.isNull("audioBufferId")) {
          options.getString("audioBufferId")
        } else {
          null
        }

      val ref = com.sherpaonnx.segment.core.SegmentLinkMapRegistry.createLinkMap(
        textBufferId = textBufferId,
        audioBufferId = audioBufferId,
      )
      val out = Arguments.createMap()
      out.putString("linkMapId", ref.linkMapId)
      promise.resolve(out)
    } catch (e: Exception) {
      promise.reject("SEGMENT_LINK_INTERNAL_ERROR", e.message, e)
    }
  }

  override fun addSegmentLink(linkMapId: String, link: ReadableMap, promise: Promise) {
    try {
      val textSegmentId = link.getString("textSegmentId") ?: ""
      val speechSegmentId = link.getString("speechSegmentId") ?: ""
      val linkType = link.getString("linkType") ?: ""
      val confidence =
        if (link.hasKey("confidence") && !link.isNull("confidence")) {
          link.getDouble("confidence").toFloat()
        } else {
          null
        }
      val metaJson =
        if (link.hasKey("meta") && !link.isNull("meta")) {
          link.getMap("meta")?.toHashMap()?.let { JSONObject(it).toString() }
        } else {
          null
        }

      val out = com.sherpaonnx.segment.core.SegmentLinkMapRegistry.addLink(
        linkMapId = linkMapId,
        textSegmentId = textSegmentId,
        speechSegmentId = speechSegmentId,
        linkTypeRaw = linkType,
        confidence = confidence,
        metaJson = metaJson,
      )
      promise.resolve(segmentLinkToWritableMap(out))
    } catch (e: com.sherpaonnx.errors.NativeCodedException) {
      promise.reject(e.code, e.message, e)
    } catch (e: IllegalArgumentException) {
      promise.reject("SEGMENT_LINK_INVALID", e.message, e)
    } catch (e: Exception) {
      promise.reject("SEGMENT_LINK_INTERNAL_ERROR", e.message, e)
    }
  }

  override fun addSegmentLinks(linkMapId: String, links: ReadableArray, promise: Promise) {
    try {
      val input = ArrayList<com.sherpaonnx.segment.core.SegmentLinkInput>(links.size())
      for (i in 0 until links.size()) {
        val link = links.getMap(i)
          ?: throw IllegalArgumentException("links[$i] must be an object")
        val metaJson =
          if (link.hasKey("meta") && !link.isNull("meta")) {
            link.getMap("meta")?.toHashMap()?.let { JSONObject(it).toString() }
          } else {
            null
          }
        input.add(
          com.sherpaonnx.segment.core.SegmentLinkInput(
            textSegmentId = link.getString("textSegmentId") ?: "",
            speechSegmentId = link.getString("speechSegmentId") ?: "",
            linkType = link.getString("linkType") ?: "",
            confidence = if (link.hasKey("confidence") && !link.isNull("confidence")) {
              link.getDouble("confidence").toFloat()
            } else {
              null
            },
            metaJson = metaJson,
          )
        )
      }

      val created = com.sherpaonnx.segment.core.SegmentLinkMapRegistry.addLinks(linkMapId, input)
      val arr = Arguments.createArray()
      created.forEach { arr.pushMap(segmentLinkToWritableMap(it)) }
      val out = Arguments.createMap()
      out.putArray("links", arr)
      promise.resolve(out)
    } catch (e: com.sherpaonnx.errors.NativeCodedException) {
      promise.reject(e.code, e.message, e)
    } catch (e: IllegalArgumentException) {
      promise.reject("SEGMENT_LINK_INVALID", e.message, e)
    } catch (e: Exception) {
      promise.reject("SEGMENT_LINK_INTERNAL_ERROR", e.message, e)
    }
  }

  override fun removeSegmentLink(linkMapId: String, linkId: String, promise: Promise) {
    try {
      com.sherpaonnx.segment.core.SegmentLinkMapRegistry.removeLink(linkMapId, linkId)
      promise.resolve(null)
    } catch (e: com.sherpaonnx.errors.NativeCodedException) {
      promise.reject(e.code, e.message, e)
    } catch (e: Exception) {
      promise.reject("SEGMENT_LINK_INTERNAL_ERROR", e.message, e)
    }
  }

  override fun getSpeechSegmentsForText(linkMapId: String, textSegmentId: String, promise: Promise) {
    try {
      val links =
        com.sherpaonnx.segment.core.SegmentLinkMapRegistry.getSpeechSegmentsForText(
          linkMapId,
          textSegmentId,
        )
      val arr = Arguments.createArray()
      links.forEach { arr.pushMap(segmentLinkToWritableMap(it)) }
      val out = Arguments.createMap()
      out.putArray("links", arr)
      promise.resolve(out)
    } catch (e: com.sherpaonnx.errors.NativeCodedException) {
      promise.reject(e.code, e.message, e)
    } catch (e: Exception) {
      promise.reject("SEGMENT_LINK_INTERNAL_ERROR", e.message, e)
    }
  }

  override fun getTextSegmentsForSpeech(linkMapId: String, speechSegmentId: String, promise: Promise) {
    try {
      val links =
        com.sherpaonnx.segment.core.SegmentLinkMapRegistry.getTextSegmentsForSpeech(
          linkMapId,
          speechSegmentId,
        )
      val arr = Arguments.createArray()
      links.forEach { arr.pushMap(segmentLinkToWritableMap(it)) }
      val out = Arguments.createMap()
      out.putArray("links", arr)
      promise.resolve(out)
    } catch (e: com.sherpaonnx.errors.NativeCodedException) {
      promise.reject(e.code, e.message, e)
    } catch (e: Exception) {
      promise.reject("SEGMENT_LINK_INTERNAL_ERROR", e.message, e)
    }
  }

  override fun getAllSegmentLinks(
    linkMapId: String,
    startIndex: Double?,
    maxCount: Double?,
    promise: Promise,
  ) {
    try {
      val from = startIndex?.toInt() ?: 0
      val count = maxCount?.toInt() ?: 1024
      val links = com.sherpaonnx.segment.core.SegmentLinkMapRegistry.getAllLinks(
        linkMapId,
        from,
        count,
      )
      val arr = Arguments.createArray()
      links.forEach { arr.pushMap(segmentLinkToWritableMap(it)) }
      val out = Arguments.createMap()
      out.putArray("links", arr)
      promise.resolve(out)
    } catch (e: com.sherpaonnx.errors.NativeCodedException) {
      promise.reject(e.code, e.message, e)
    } catch (e: Exception) {
      promise.reject("SEGMENT_LINK_INTERNAL_ERROR", e.message, e)
    }
  }

  override fun getSegmentLinkCount(linkMapId: String, promise: Promise) {
    try {
      promise.resolve(com.sherpaonnx.segment.core.SegmentLinkMapRegistry.getCount(linkMapId))
    } catch (e: com.sherpaonnx.errors.NativeCodedException) {
      promise.reject(e.code, e.message, e)
    } catch (e: Exception) {
      promise.reject("SEGMENT_LINK_INTERNAL_ERROR", e.message, e)
    }
  }

  override fun getSegmentLinkMapInfo(linkMapId: String, promise: Promise) {
    try {
      val info = com.sherpaonnx.segment.core.SegmentLinkMapRegistry.getInfo(linkMapId)
      val out = Arguments.createMap()
      out.putString("linkMapId", info.linkMapId)
      out.putInt("linkCount", info.linkCount)
      if (info.textBufferId != null) out.putString("textBufferId", info.textBufferId)
      if (info.audioBufferId != null) out.putString("audioBufferId", info.audioBufferId)
      promise.resolve(out)
    } catch (e: com.sherpaonnx.errors.NativeCodedException) {
      promise.reject(e.code, e.message, e)
    } catch (e: Exception) {
      promise.reject("SEGMENT_LINK_INTERNAL_ERROR", e.message, e)
    }
  }

  override fun releaseSegmentLinkMap(linkMapId: String, promise: Promise) {
    try {
      com.sherpaonnx.segment.core.SegmentLinkMapRegistry.release(linkMapId)
      promise.resolve(null)
    } catch (e: com.sherpaonnx.errors.NativeCodedException) {
      promise.reject(e.code, e.message, e)
    } catch (e: Exception) {
      promise.reject("SEGMENT_LINK_INTERNAL_ERROR", e.message, e)
    }
  }

  // ==================== STT Methods ====================

  override fun transcribe(instanceId: String, bufferId: String, textOutBufferId: String, promise: Promise) {
    runOffModuleThread("stt:$instanceId", promise, "STT_TRANSCRIBE_FAILED") {
      sttHelper.transcribe(instanceId, bufferId, textOutBufferId, promise)
    }
  }

  override fun setSttConfig(instanceId: String, options: ReadableMap, promise: Promise) {
    runOffModuleThread("stt:$instanceId", promise, "STT_CONFIG_FAILED") {
      sttHelper.setSttConfig(instanceId, options, promise)
    }
  }

  // ==================== TTS Methods ====================

  /**
   * Initialize TTS with model directory.
   */
  override fun initializeTts(
    instanceId: String,
    options: ReadableMap,
    promise: Promise
  ) {
    // Init, param update (re-init) and destroy of one instance run serially off the module thread.
    runOffModuleInit("tts:$instanceId", promise, "TTS_INIT_FAILED") { initPromise ->
      commonTtsHelper.initializeTts(instanceId, options, initPromise)
    }
  }

  /**
   * Detect TTS model type and structure without initializing the engine.
   */
  override fun detectTtsModel(
    modelDir: String,
    assetName: String?,
    modelType: String?,
    quantization: String?,
    promise: Promise,
  ) {
    runDetect(promise, "TTS_DETECT_FAILED") {
      commonTtsHelper.detectTtsModel(modelDir, assetName, modelType, quantization, promise)
    }
  }

  /**
   * Update TTS params by re-initializing with stored config.
   */
  override fun updateTtsParams(
    instanceId: String,
    noiseScale: Double?,
    noiseScaleW: Double?,
    lengthScale: Double?,
    promise: Promise
  ) {
    runOffModuleThread("tts:$instanceId", promise, "TTS_UPDATE_FAILED") {
      offlineTtsHelper.updateTtsParams(instanceId, noiseScale, noiseScaleW, lengthScale, promise)
    }
  }

  /**
   * Buffer-to-buffer TTS synthesis.
   */
  override fun synthesizeTts(instanceId: String, textInBufferId: String, audioOutBufferId: String, options: ReadableMap?, promise: Promise) {
    offlineTtsHelper.synthesizeTts(instanceId, textInBufferId, audioOutBufferId, options, promise)
  }

  override fun cancelTtsSynthesis(operationId: String, promise: Promise) {
    offlineTtsHelper.cancelTtsSynthesis(operationId, promise)
  }

  override fun initializeAlignment(instanceId: String, options: ReadableMap, promise: Promise) {
    runOffModuleInit("alignment:$instanceId", promise, "ALIGNMENT_INIT_FAILED") { initPromise ->
      alignmentHelper.initializeAlignment(instanceId, options, initPromise)
    }
  }

  override fun destroyAlignment(instanceId: String, promise: Promise) {
    runOffModuleThread("alignment:$instanceId", promise, "ALIGNMENT_DESTROY_FAILED") {
      alignmentHelper.destroyAlignment(instanceId, promise)
    }
  }

  override fun alignOfflineTextToAudio(
    instanceId: String,
    textInBufferId: String,
    audioInBufferId: String,
    segmentOutBufferId: String,
    mode: String,
    granularity: String,
    options: ReadableMap?,
    promise: Promise,
  ) {
    alignmentHelper.alignOfflineTextToAudio(
      instanceId,
      textInBufferId,
      audioInBufferId,
      segmentOutBufferId,
      mode,
      granularity,
      options,
      promise
    )
  }

  override fun alignAccurateForcedCtcFromPcm(
    instanceId: String,
    windowText: String,
    pcm: ReadableMap,
    sampleRate: Double,
    granularity: String,
    language: String?,
    promise: Promise,
  ) {
    alignmentHelper.alignAccurateForcedCtcFromPcm(
      instanceId,
      windowText,
      pcm,
      sampleRate,
      granularity,
      language,
      promise,
    )
  }

  override fun alignAccurateFromPcm(
    instanceId: String,
    text: String,
    pcm: ReadableMap,
    sampleRate: Double,
    granularity: String,
    language: String?,
    promise: Promise,
  ) {
    alignmentHelper.alignAccurateFromPcm(
      instanceId,
      text,
      pcm,
      sampleRate,
      granularity,
      language,
      promise,
    )
  }

  override fun startTtsOfflineLivePipeline(
    instanceId: String,
    textInLiveBufferId: String,
    audioOutLiveBufferId: String,
    options: ReadableMap,
    promise: Promise
  ) {
    runOffModuleThread("tts:$instanceId", promise, "TTS_OFFLINE_LIVE_PIPELINE_FAILED") {
      offlineTtsHelper.startTtsOfflineLivePipeline(
        instanceId,
        textInLiveBufferId,
        audioOutLiveBufferId,
        options,
        promise
      )
    }
  }

  override fun createPcmPlayer(
    playerId: String,
    audioBufferId: String,
    volume: Double,
    startAtUs: Double,
    autoplay: Boolean,
    promise: Promise
  ) {
    pcmPlayerService.create(playerId, audioBufferId, volume, startAtUs, autoplay, promise)
  }

  override fun listAvailableOutputDevices(promise: Promise) {
    pcmPlayerService.listAvailableOutputDevices(promise)
  }

  override fun pausePcmPlayer(playerId: String, promise: Promise) {
    pcmPlayerService.pause(playerId, promise)
  }

  override fun resumePcmPlayer(playerId: String, promise: Promise) {
    pcmPlayerService.resume(playerId, promise)
  }

  override fun seekPcmPlayer(playerId: String, positionUs: Double, promise: Promise) {
    pcmPlayerService.seekTo(playerId, positionUs, promise)
  }

  override fun restartPcmPlayer(playerId: String, promise: Promise) {
    pcmPlayerService.restart(playerId, promise)
  }

  override fun getPcmPlayerStatus(playerId: String, promise: Promise) {
    pcmPlayerService.getStatus(playerId, promise)
  }

  override fun destroyPcmPlayer(playerId: String, promise: Promise) {
    pcmPlayerService.destroy(playerId, promise)
  }

  /**
   * Get TTS sample rate.
   */
  override fun getTtsSampleRate(instanceId: String, promise: Promise) {
    commonTtsHelper.getTtsSampleRate(instanceId, promise)
  }

  /**
   * Get number of speakers.
   */
  override fun getTtsNumSpeakers(instanceId: String, promise: Promise) {
    commonTtsHelper.getTtsNumSpeakers(instanceId, promise)
  }

  /**
   * Release TTS resources.
   */
  override fun destroyTts(instanceId: String, promise: Promise) {
    runOffModuleThread("tts:$instanceId", promise, "TTS_DESTROY_FAILED") {
      commonTtsHelper.destroyTts(instanceId, promise)
    }
  }

  // ==================== Speech Enhancement Methods ====================

  override fun detectEnhancementModel(
    modelDir: String,
    assetName: String?,
    modelType: String?,
    quantization: String?,
    promise: Promise
  ) {
    runDetect(promise, "ENHANCEMENT_DETECT_FAILED") {
      enhancementHelper.detectEnhancementModel(modelDir, assetName, modelType, quantization, promise)
    }
  }

  override fun detectSeparationModel(
    modelDir: String,
    assetName: String?,
    modelType: String?,
    quantization: String?,
    promise: Promise
  ) {
    runDetect(promise, "SEPARATION_DETECT_FAILED") {
      separationHelper.detectSeparationModel(modelDir, assetName, modelType, quantization, promise)
    }
  }

  override fun detectSpeakerEmbeddingModel(
    modelDir: String,
    assetName: String?,
    modelType: String?,
    quantization: String?,
    promise: Promise
  ) {
    runDetect(promise, "SPEAKER_EMBEDDING_DETECT_FAILED") {
      speakerEmbeddingHelper.detectSpeakerEmbeddingModel(modelDir, assetName, modelType, quantization, promise)
    }
  }

  override fun detectDiarizationModel(
    modelDir: String,
    assetName: String?,
    modelType: String?,
    quantization: String?,
    promise: Promise
  ) {
    runDetect(promise, "DIARIZATION_DETECT_FAILED") {
      diarizationHelper.detectDiarizationModel(modelDir, assetName, modelType, quantization, promise)
    }
  }

  override fun detectLanguageIdModel(
    modelDir: String,
    assetName: String?,
    modelType: String?,
    quantization: String?,
    promise: Promise
  ) {
    runDetect(promise, "LANGUAGE_ID_DETECT_FAILED") {
      try {
        val result = Companion.nativeDetectLanguageIdModel(
          modelDir.takeIf { it.isNotBlank() },
          assetName?.takeIf { it.isNotBlank() },
          modelType ?: "auto",
          quantization
        )
        if (result == null) {
          android.util.Log.e(NAME, "LANGUAGE_ID_DETECT_FAILED: Language ID model detection returned null")
          promise.reject("LANGUAGE_ID_DETECT_FAILED", "Language ID model detection returned null")
          return@runDetect
        }
        val success = result["success"] as? Boolean ?: false
        val detectedModels = result["detectedModels"] as? ArrayList<*>
          ?: arrayListOf<HashMap<String, String>>()
        val modelTypeStr = result["modelType"] as? String
        val paths = result["paths"] as? HashMap<*, *>

        val resultMap = Arguments.createMap()
        resultMap.putBoolean("success", success)
        resultMap.putBoolean("isStreaming", false)
        val modelsArray = Arguments.createArray()
        for (model in detectedModels) {
          val modelMap = model as? HashMap<*, *>
          if (modelMap != null) {
            val entry = Arguments.createMap()
            entry.putString("type", modelMap["type"] as? String ?: "")
            entry.putString("modelDir", modelMap["modelDir"] as? String ?: "")
            modelsArray.pushMap(entry)
          }
        }
        resultMap.putArray("detectedModels", modelsArray)
        if (modelTypeStr != null) {
          resultMap.putString("modelType", modelTypeStr)
        }
        val detectionSources = result["detectionSources"] as? ArrayList<*>
        if (detectionSources != null) {
          val sourcesArray = Arguments.createArray()
          for (src in detectionSources) {
            if (src is String) sourcesArray.pushString(src)
          }
          resultMap.putArray("detectionSources", sourcesArray)
        }
        val languages = result["languages"] as? ArrayList<*>
        if (languages != null) {
          val langArray = Arguments.createArray()
          for (lang in languages) {
            if (lang is HashMap<*, *>) {
              val langMap = Arguments.createMap()
              langMap.putString("id", lang["id"] as? String ?: "")
              langMap.putString("iso6391Hint", lang["iso6391Hint"] as? String ?: "")
              langArray.pushMap(langMap)
            }
          }
          resultMap.putArray("languages", langArray)
        }
        val quant = result["quantization"] as? String
        if (!quant.isNullOrBlank()) {
          resultMap.putString("quantization", quant)
        }
        if (paths != null) {
          val pathsMap = Arguments.createMap()
          val encoder = paths["encoder"] as? String
          val decoder = paths["decoder"] as? String
          if (!encoder.isNullOrBlank()) pathsMap.putString("encoder", encoder)
          if (!decoder.isNullOrBlank()) pathsMap.putString("decoder", decoder)
          resultMap.putMap("paths", pathsMap)
        }
        if (!success) {
          val error = result["error"] as? String
          if (!error.isNullOrBlank()) {
            resultMap.putString("error", error)
          }
        }
        promise.resolve(resultMap)
      } catch (e: Exception) {
        Log.e(NAME, "detectLanguageIdModel failed", e)
        promise.reject("LANGUAGE_ID_DETECT_FAILED", "Language ID model detection failed: ${e.message}", e)
      }
    }
  }

  override fun detectKwsModel(
    modelDir: String,
    assetName: String?,
    modelType: String?,
    quantization: String?,
    promise: Promise
  ) {
    runDetect(promise, "KWS_DETECT_FAILED") {
      try {
        val result = Companion.nativeDetectKwsModel(
          modelDir.takeIf { it.isNotBlank() },
          assetName?.takeIf { it.isNotBlank() },
          modelType ?: "auto",
          quantization
        ) ?: run {
          promise.reject("KWS_DETECT_FAILED", "KWS model detection returned null")
          return@runDetect
        }
        val out = Arguments.createMap()
        out.putBoolean("success", result["success"] as? Boolean ?: false)
        out.putBoolean("isStreaming", result["isStreaming"] as? Boolean ?: false)
        (result["error"] as? String)?.takeIf { it.isNotBlank() }?.let { out.putString("error", it) }
        (result["modelType"] as? String)?.let { out.putString("modelType", it) }
        (result["quantization"] as? String)?.takeIf { it.isNotBlank() }?.let {
          out.putString("quantization", it)
        }
        val models = Arguments.createArray()
        for (model in result["detectedModels"] as? ArrayList<*> ?: arrayListOf<Any>()) {
          if (model is HashMap<*, *>) {
            val entry = Arguments.createMap()
            entry.putString("type", model["type"] as? String ?: "")
            entry.putString("modelDir", model["modelDir"] as? String ?: "")
            models.pushMap(entry)
          }
        }
        out.putArray("detectedModels", models)
        (result["detectionSources"] as? ArrayList<*>)?.let { values ->
          val sources = Arguments.createArray()
          values.filterIsInstance<String>().forEach { sources.pushString(it) }
          out.putArray("detectionSources", sources)
        }
        (result["languages"] as? ArrayList<*>)?.let { values ->
          val languages = Arguments.createArray()
          values.filterIsInstance<HashMap<*, *>>().forEach { value ->
            val language = Arguments.createMap()
            language.putString("id", value["id"] as? String ?: "")
            language.putString("iso6391Hint", value["iso6391Hint"] as? String ?: "")
            languages.pushMap(language)
          }
          out.putArray("languages", languages)
        }
        (result["paths"] as? HashMap<*, *>)?.let { values ->
          val paths = Arguments.createMap()
          listOf("encoder", "decoder", "joiner", "tokens", "keywords").forEach { key ->
            (values[key] as? String)?.takeIf { it.isNotBlank() }?.let { paths.putString(key, it) }
          }
          out.putMap("paths", paths)
        }
        promise.resolve(out)
      } catch (e: Exception) {
        Log.e(NAME, "detectKwsModel failed", e)
        promise.reject("KWS_DETECT_FAILED", "KWS model detection failed: ${e.message}", e)
      }
    }
  }

  override fun detectAudioTaggingModel(
    modelDir: String,
    assetName: String?,
    modelType: String?,
    quantization: String?,
    promise: Promise
  ) {
    runDetect(promise, "AUDIO_TAGGING_DETECT_FAILED") {
      try {
        val result = Companion.nativeDetectAudioTaggingModel(
          modelDir.takeIf { it.isNotBlank() },
          assetName?.takeIf { it.isNotBlank() },
          modelType ?: "auto",
          quantization
        ) ?: run {
          promise.reject("AUDIO_TAGGING_DETECT_FAILED", "Audio tagging model detection returned null")
          return@runDetect
        }
        val out = Arguments.createMap()
        out.putBoolean("success", result["success"] as? Boolean ?: false)
        out.putBoolean("isStreaming", result["isStreaming"] as? Boolean ?: false)
        (result["error"] as? String)?.takeIf { it.isNotBlank() }?.let { out.putString("error", it) }
        (result["modelType"] as? String)?.let { out.putString("modelType", it) }
        (result["quantization"] as? String)?.takeIf { it.isNotBlank() }?.let {
          out.putString("quantization", it)
        }
        val models = Arguments.createArray()
        for (model in result["detectedModels"] as? ArrayList<*> ?: arrayListOf<Any>()) {
          if (model is HashMap<*, *>) {
            val entry = Arguments.createMap()
            entry.putString("type", model["type"] as? String ?: "")
            entry.putString("modelDir", model["modelDir"] as? String ?: "")
            models.pushMap(entry)
          }
        }
        out.putArray("detectedModels", models)
        (result["detectionSources"] as? ArrayList<*>)?.let { values ->
          val sources = Arguments.createArray()
          values.filterIsInstance<String>().forEach { sources.pushString(it) }
          out.putArray("detectionSources", sources)
        }
        (result["languages"] as? ArrayList<*>)?.let { values ->
          val languages = Arguments.createArray()
          values.filterIsInstance<HashMap<*, *>>().forEach { value ->
            val language = Arguments.createMap()
            language.putString("id", value["id"] as? String ?: "")
            language.putString("iso6391Hint", value["iso6391Hint"] as? String ?: "")
            languages.pushMap(language)
          }
          out.putArray("languages", languages)
        }
        (result["paths"] as? HashMap<*, *>)?.let { values ->
          val paths = Arguments.createMap()
          listOf("model", "labels").forEach { key ->
            (values[key] as? String)?.takeIf { it.isNotBlank() }?.let { paths.putString(key, it) }
          }
          out.putMap("paths", paths)
        }
        promise.resolve(out)
      } catch (e: Exception) {
        Log.e(NAME, "detectAudioTaggingModel failed", e)
        promise.reject("AUDIO_TAGGING_DETECT_FAILED", "Audio tagging model detection failed: ${e.message}", e)
      }
    }
  }

  override fun initializeKws(
    instanceId: String,
    options: ReadableMap,
    promise: Promise
  ) {
    runOffModuleInit("kws:$instanceId", promise, "KWS_INIT_FAILED") { initPromise ->
      kwsHelper.initializeKws(instanceId, options, initPromise)
    }
  }

  override fun startKwsPipeline(
    instanceId: String,
    audioInLiveBufferId: String,
    textOutLiveBufferId: String,
    chunkSize: Double?,
    keywords: String?,
    promise: Promise
  ) {
    runOffModuleThread("kws:$instanceId", promise, "KWS_INTERNAL_ERROR") {
      kwsHelper.startKwsPipeline(
        instanceId,
        audioInLiveBufferId,
        textOutLiveBufferId,
        chunkSize?.toInt(),
        keywords,
        promise,
      )
    }
  }

  override fun destroyKws(instanceId: String, promise: Promise) {
    runOffModuleThread("kws:$instanceId", promise, "KWS_DESTROY_FAILED") {
      kwsHelper.destroyKws(instanceId, promise)
    }
  }

  override fun initializeAudioTagging(
    instanceId: String,
    options: ReadableMap,
    promise: Promise
  ) {
    runOffModuleInit("audioTagging:$instanceId", promise, "AUDIO_TAGGING_INIT_FAILED") { initPromise ->
      audioTaggingHelper.initializeAudioTagging(instanceId, options, initPromise)
    }
  }

  override fun tagAudioOffline(
    instanceId: String,
    audioBufferId: String,
    topK: Double?,
    startSample: Double?,
    endSample: Double?,
    promise: Promise
  ) {
    // Queued behind the instance's init (same key), so a call that follows an init is not
    // reordered ahead of it.
    runOffModuleThread("audioTagging:$instanceId", promise, "AUDIO_TAGGING_FAILED") {
      audioTaggingHelper.tagAudioOffline(
        instanceId,
        audioBufferId,
        topK,
        startSample,
        endSample,
        promise,
      )
    }
  }

  override fun destroyAudioTagging(instanceId: String, promise: Promise) {
    runOffModuleThread("audioTagging:$instanceId", promise, "AUDIO_TAGGING_DESTROY_FAILED") {
      audioTaggingHelper.destroyAudioTagging(instanceId, promise)
    }
  }

  override fun startAudioTaggingOfflineLivePipeline(
    instanceId: String,
    audioInLiveBufferId: String,
    textOutLiveBufferId: String,
    options: ReadableMap,
    promise: Promise
  ) {
    runOffModuleThread("audioTagging:$instanceId", promise, "AUDIO_TAGGING_FAILED") {
      audioTaggingLivePipelineHelper.startAudioTaggingOfflineLivePipeline(
        instanceId,
        audioInLiveBufferId,
        textOutLiveBufferId,
        options,
        promise,
      )
    }
  }

  override fun initializeLanguageId(
    instanceId: String,
    options: ReadableMap,
    promise: Promise
  ) {
    runOffModuleInit("languageId:$instanceId", promise, "LANGUAGE_ID_INIT_FAILED") { initPromise ->
      languageIdHelper.initializeLanguageId(instanceId, options, initPromise)
    }
  }

  override fun identifyLanguageOffline(
    instanceId: String,
    audioBufferId: String,
    startSample: Double?,
    endSample: Double?,
    promise: Promise
  ) {
    // Queued behind the instance's init (same key), so a call that follows an init is not
    // reordered ahead of it.
    runOffModuleThread("languageId:$instanceId", promise, "LANGUAGE_ID_FAILED") {
      languageIdHelper.identifyLanguageOffline(instanceId, audioBufferId, startSample, endSample, promise)
    }
  }

  override fun destroyLanguageId(
    instanceId: String,
    promise: Promise
  ) {
    runOffModuleThread("languageId:$instanceId", promise, "LANGUAGE_ID_DESTROY_FAILED") {
      languageIdHelper.destroyLanguageId(instanceId, promise)
    }
  }

  override fun labelLanguageIdOfflineSegments(
    instanceId: String,
    audioInId: String,
    segmentsInId: String,
    segmentsOutId: String,
    promise: Promise
  ) {
    // Queued behind the instance's init (same key), so a call that follows an init is not
    // reordered ahead of it.
    runOffModuleThread("languageId:$instanceId", promise, "LANGUAGE_ID_FAILED") {
      languageIdHelper.labelLanguageIdOfflineSegments(
        instanceId,
        audioInId,
        segmentsInId,
        segmentsOutId,
        promise
      )
    }
  }

  override fun startLanguageIdOfflineLivePipeline(
    instanceId: String,
    audioInLiveBufferId: String,
    textOutLiveBufferId: String,
    options: ReadableMap,
    promise: Promise
  ) {
    runOffModuleThread("languageId:$instanceId", promise, "LANGUAGE_ID_FAILED") {
      languageIdLivePipelineHelper.startLanguageIdOfflineLivePipeline(
        instanceId,
        audioInLiveBufferId,
        textOutLiveBufferId,
        options,
        promise
      )
    }
  }

  override fun initializeDiarization(
    instanceId: String,
    options: ReadableMap,
    promise: Promise
  ) {
    runOffModuleInit("diarization:$instanceId", promise, "DIARIZATION_INIT_FAILED") { initPromise ->
      diarizationHelper.initializeDiarization(instanceId, options, initPromise)
    }
  }

  override fun diarizeOffline(
    instanceId: String,
    audioInBufferId: String,
    segmentsOutBufferId: String,
    includeOverlap: Boolean?,
    operationId: String?,
    promise: Promise
  ) {
    // Queued behind the instance's init (same key), so a call that follows an init is not
    // reordered ahead of it.
    runOffModuleThread("diarization:$instanceId", promise, "DIARIZATION_FAILED") {
      diarizationHelper.diarizeOffline(
        instanceId,
        audioInBufferId,
        segmentsOutBufferId,
        includeOverlap == true,
        operationId?.trim()?.takeIf { it.isNotEmpty() },
        promise,
      )
    }
  }

  override fun reclusterDiarization(
    instanceId: String,
    numClusters: Double,
    threshold: Double,
    computeConfidence: Boolean,
    promise: Promise
  ) {
    // Queued behind the instance's init (same key), so a call that follows an init is not
    // reordered ahead of it.
    runOffModuleThread("diarization:$instanceId", promise, "DIARIZATION_FAILED") {
      diarizationHelper.reclusterDiarization(
        instanceId,
        numClusters,
        threshold,
        computeConfidence,
        promise,
      )
    }
  }

  override fun getDiarizationClusterEmbeddings(instanceId: String, promise: Promise) {
    // Queued behind the instance's init (same key), so a call that follows an init is not
    // reordered ahead of it.
    runOffModuleThread("diarization:$instanceId", promise, "DIARIZATION_FAILED") {
      diarizationHelper.getDiarizationClusterEmbeddings(instanceId, promise)
    }
  }

  override fun cancelDiarization(instanceId: String, promise: Promise) {
    diarizationHelper.cancelDiarization(instanceId, promise)
  }

  override fun destroyDiarization(instanceId: String, promise: Promise) {
    runOffModuleThread("diarization:$instanceId", promise, "DIARIZATION_DESTROY_FAILED") {
      diarizationHelper.destroyDiarization(instanceId, promise)
    }
  }

  override fun initializeStreamingDiarization(
    instanceId: String,
    options: ReadableMap,
    promise: Promise,
  ) {
    runOffModuleInit("streamingDiarization:$instanceId", promise, "DIARIZATION_INIT_FAILED") { initPromise ->
      diarizationHelper.initializeStreamingDiarization(instanceId, options, initPromise)
    }
  }

  override fun startStreamingDiarizationPipeline(
    instanceId: String,
    audioInBufferId: String,
    segmentsOutBufferId: String,
    options: ReadableMap?,
    promise: Promise,
  ) {
    runOffModuleThread("streamingDiarization:$instanceId", promise, "DIARIZATION_FAILED") {
      diarizationHelper.startStreamingDiarizationPipeline(
        instanceId,
        audioInBufferId,
        segmentsOutBufferId,
        options,
        promise,
      )
    }
  }

  override fun feedStreamingDiarization(
    instanceId: String,
    audioInBufferId: String,
    promise: Promise,
  ) {
    // Queued behind the instance's init (same key), so a call that follows an init is not
    // reordered ahead of it.
    runOffModuleThread("streamingDiarization:$instanceId", promise, "DIARIZATION_FAILED") {
      diarizationHelper.feedStreamingDiarization(instanceId, audioInBufferId, promise)
    }
  }

  override fun flushStreamingDiarization(instanceId: String, promise: Promise) {
    // Queued behind the instance's init (same key), so a call that follows an init is not
    // reordered ahead of it.
    runOffModuleThread("streamingDiarization:$instanceId", promise, "DIARIZATION_FAILED") {
      diarizationHelper.flushStreamingDiarization(instanceId, promise)
    }
  }

  override fun resetStreamingDiarization(instanceId: String, promise: Promise) {
    // Queued behind the instance's init (same key), so a call that follows an init is not
    // reordered ahead of it.
    runOffModuleThread("streamingDiarization:$instanceId", promise, "DIARIZATION_FAILED") {
      diarizationHelper.resetStreamingDiarization(instanceId, promise)
    }
  }

  override fun destroyStreamingDiarization(instanceId: String, promise: Promise) {
    runOffModuleThread("streamingDiarization:$instanceId", promise, "DIARIZATION_DESTROY_FAILED") {
      diarizationHelper.destroyStreamingDiarization(instanceId, promise)
    }
  }

  override fun initializeSpeakerEmbeddingExtractor(
    instanceId: String,
    options: ReadableMap,
    promise: Promise
  ) {
    runOffModuleInit("speakerEmbedding:$instanceId", promise, "SPEAKER_EMBEDDING_INIT_FAILED") { initPromise ->
      speakerEmbeddingHelper.initializeSpeakerEmbeddingExtractor(instanceId, options, initPromise)
    }
  }

  override fun computeSpeakerEmbeddingOffline(
    instanceId: String,
    audioBufferId: String,
    startSample: Double?,
    endSample: Double?,
    operationId: String?,
    promise: Promise
  ) {
    // Queued behind the instance's init (same key), so a call that follows an init is not
    // reordered ahead of it.
    runOffModuleThread("speakerEmbedding:$instanceId", promise, "SPEAKER_EMBEDDING_COMPUTE_FAILED") {
      speakerEmbeddingHelper.computeSpeakerEmbeddingOffline(
        instanceId,
        audioBufferId,
        startSample,
        endSample,
        operationId,
        promise,
      )
    }
  }

  override fun cancelSpeakerEmbedding(operationId: String, promise: Promise) {
    speakerEmbeddingHelper.cancelSpeakerEmbedding(operationId, promise)
  }

  override fun identifySpeakerOffline(
    instanceId: String,
    managerId: String,
    audioBufferId: String,
    threshold: Double,
    startSample: Double?,
    endSample: Double?,
    operationId: String?,
    promise: Promise
  ) {
    // Queued behind the instance's init (same key), so a call that follows an init is not
    // reordered ahead of it.
    runOffModuleThread("speakerEmbedding:$instanceId", promise, "SPEAKER_EMBEDDING_COMPUTE_FAILED") {
      speakerEmbeddingHelper.identifySpeakerOffline(
        instanceId,
        managerId,
        audioBufferId,
        threshold,
        startSample,
        endSample,
        operationId,
        promise,
      )
    }
  }

  override fun verifySpeakerOffline(
    instanceId: String,
    managerId: String,
    audioBufferId: String,
    name: String,
    threshold: Double,
    startSample: Double?,
    endSample: Double?,
    promise: Promise
  ) {
    runOffModuleThread("speakerEmbedding:$instanceId", promise, "SPEAKER_EMBEDDING_COMPUTE_FAILED") {
      speakerEmbeddingHelper.verifySpeakerOffline(
        instanceId,
        managerId,
        audioBufferId,
        name,
        threshold,
        startSample,
        endSample,
        promise,
      )
    }
  }

  override fun enrollSpeakerOffline(
    instanceId: String,
    managerId: String,
    name: String,
    audioBufferIds: ReadableArray,
    startSamples: ReadableArray?,
    endSamples: ReadableArray?,
    promise: Promise,
  ) {
    runOffModuleThread("speakerEmbedding:$instanceId", promise, "SPEAKER_EMBEDDING_COMPUTE_FAILED") {
      speakerEmbeddingHelper.enrollSpeakerOffline(
        instanceId,
        managerId,
        name,
        audioBufferIds,
        startSamples,
        endSamples,
        promise,
      )
    }
  }

  override fun labelSpeakerIdentificationOfflineSegments(
    instanceId: String,
    managerId: String,
    audioInId: String,
    segmentsInId: String,
    segmentsOutId: String,
    threshold: Double,
    promise: Promise
  ) {
    // Queued behind the instance's init (same key), so a call that follows an init is not
    // reordered ahead of it.
    runOffModuleThread("speakerEmbedding:$instanceId", promise, "SPEAKER_EMBEDDING_COMPUTE_FAILED") {
      speakerEmbeddingHelper.labelSpeakerIdentificationOfflineSegments(
        instanceId,
        managerId,
        audioInId,
        segmentsInId,
        segmentsOutId,
        threshold,
        promise
      )
    }
  }

  override fun startSpeakerIdentificationOfflineLivePipeline(
    instanceId: String,
    managerId: String,
    audioInLiveBufferId: String,
    segmentsOutLiveBufferId: String,
    options: ReadableMap,
    promise: Promise,
  ) {
    runOffModuleThread("speakerEmbedding:$instanceId", promise, "SPEAKER_IDENTIFICATION_LABEL_FAILED") {
      speakerIdentificationLivePipelineHelper.startSpeakerIdentificationOfflineLivePipeline(
        instanceId = instanceId,
        managerId = managerId,
        audioInLiveBufferId = audioInLiveBufferId,
        segmentsOutLiveBufferId = segmentsOutLiveBufferId,
        options = options,
        promise = promise,
      )
    }
  }

  override fun destroySpeakerEmbeddingExtractor(instanceId: String, promise: Promise) {
    runOffModuleThread("speakerEmbedding:$instanceId", promise, "SPEAKER_EMBEDDING_DESTROY_FAILED") {
      speakerEmbeddingHelper.destroySpeakerEmbeddingExtractor(instanceId, promise)
    }
  }

  override fun createSpeakerEmbeddingManager(
    managerId: String,
    dim: Double,
    promise: Promise
  ) {
    speakerEmbeddingHelper.createSpeakerEmbeddingManager(managerId, dim, promise)
  }

  override fun speakerEmbeddingManagerAdd(
    managerId: String,
    name: String,
    embeddings: ReadableArray,
    count: Double,
    promise: Promise
  ) {
    speakerEmbeddingHelper.speakerEmbeddingManagerAdd(
      managerId,
      name,
      embeddings,
      count,
      promise,
    )
  }

  override fun speakerEmbeddingManagerRemove(
    managerId: String,
    name: String,
    promise: Promise
  ) {
    speakerEmbeddingHelper.speakerEmbeddingManagerRemove(managerId, name, promise)
  }

  override fun speakerEmbeddingManagerSearch(
    managerId: String,
    embedding: ReadableArray,
    threshold: Double,
    promise: Promise
  ) {
    speakerEmbeddingHelper.speakerEmbeddingManagerSearch(
      managerId,
      embedding,
      threshold,
      promise,
    )
  }

  override fun speakerEmbeddingManagerVerify(
    managerId: String,
    name: String,
    embedding: ReadableArray,
    threshold: Double,
    promise: Promise
  ) {
    speakerEmbeddingHelper.speakerEmbeddingManagerVerify(
      managerId,
      name,
      embedding,
      threshold,
      promise,
    )
  }

  override fun speakerEmbeddingManagerContains(
    managerId: String,
    name: String,
    promise: Promise
  ) {
    speakerEmbeddingHelper.speakerEmbeddingManagerContains(managerId, name, promise)
  }

  override fun speakerEmbeddingManagerNumSpeakers(managerId: String, promise: Promise) {
    speakerEmbeddingHelper.speakerEmbeddingManagerNumSpeakers(managerId, promise)
  }

  override fun speakerEmbeddingManagerAllSpeakerNames(managerId: String, promise: Promise) {
    speakerEmbeddingHelper.speakerEmbeddingManagerAllSpeakerNames(managerId, promise)
  }

  override fun speakerEmbeddingManagerGetEmbedding(
    managerId: String,
    name: String,
    promise: Promise
  ) {
    speakerEmbeddingHelper.speakerEmbeddingManagerGetEmbedding(managerId, name, promise)
  }

  override fun destroySpeakerEmbeddingManager(managerId: String, promise: Promise) {
    speakerEmbeddingHelper.destroySpeakerEmbeddingManager(managerId, promise)
  }

  override fun initializeSeparation(
    instanceId: String,
    options: ReadableMap,
    promise: Promise
  ) {
    runOffModuleInit("separation:$instanceId", promise, "SEPARATION_INIT_FAILED") { initPromise ->
      separationHelper.initializeSeparation(instanceId, options, initPromise)
    }
  }

  override fun separateOfflineAudioBuffers(
    instanceId: String,
    audioInBufferId: String,
    audioOutBufferIds: ReadableArray,
    operationId: String?,
    promise: Promise
  ) {
    runOffModuleThread("separation:$instanceId", promise, "SEPARATION_FAILED") {
      separationHelper.separateOfflineAudioBuffers(
        instanceId,
        audioInBufferId,
        audioOutBufferIds,
        operationId,
        promise,
      )
    }
  }

  override fun getSeparationSampleRate(instanceId: String, promise: Promise) {
    separationHelper.getSampleRate(instanceId, promise)
  }

  override fun getSeparationNumStems(instanceId: String, promise: Promise) {
    separationHelper.getNumStems(instanceId, promise)
  }

  override fun destroySeparation(instanceId: String, promise: Promise) {
    runOffModuleThread("separation:$instanceId", promise, "SEPARATION_DESTROY_FAILED") {
      separationHelper.destroySeparation(instanceId, promise)
    }
  }

  override fun startSeparationOfflineLivePipeline(
    instanceId: String,
    audioInLiveBufferId: String,
    audioOutLiveBufferIds: ReadableArray,
    options: ReadableMap,
    promise: Promise,
  ) {
    runOffModuleThread("separation:$instanceId", promise, "SEPARATION_FAILED") {
      separationHelper.startSeparationOfflineLivePipeline(
        instanceId,
        audioInLiveBufferId,
        audioOutLiveBufferIds,
        options,
        promise,
      )
    }
  }

  override fun detectAlignmentModel(
    modelDir: String,
    modelType: String?,
    quantization: String?,
    promise: Promise
  ) {
    runDetect(promise, "ALIGNMENT_DETECT_FAILED") {
      try {
        val result = Companion.nativeDetectAlignmentModel(modelDir, modelType ?: "auto", quantization)
        if (result == null) {
          android.util.Log.e(NAME, "ALIGNMENT_DETECT_FAILED: Alignment model detection returned null")
          promise.reject("ALIGNMENT_DETECT_FAILED", "Alignment model detection returned null")
          return@runDetect
        }
        val success = result["success"] as? Boolean ?: false
        val detectedModels = result["detectedModels"] as? ArrayList<*>
          ?: arrayListOf<HashMap<String, String>>()
        val modelTypeStr = result["modelType"] as? String
        val paths = result["paths"] as? HashMap<*, *>

        val resultMap = Arguments.createMap()
        resultMap.putBoolean("success", success)
        val modelsArray = Arguments.createArray()
        for (model in detectedModels) {
          val modelMap = model as? HashMap<*, *>
          if (modelMap != null) {
            val entry = Arguments.createMap()
            entry.putString("type", modelMap["type"] as? String ?: "")
            entry.putString("modelDir", modelMap["modelDir"] as? String ?: "")
            modelsArray.pushMap(entry)
          }
        }
        resultMap.putArray("detectedModels", modelsArray)
        if (modelTypeStr != null) {
          resultMap.putString("modelType", modelTypeStr)
        }
        val alignmentModelPath = paths?.get("model") as? String
        if (!alignmentModelPath.isNullOrBlank()) {
          val pathsMap = Arguments.createMap()
          pathsMap.putString("model", alignmentModelPath)
          resultMap.putMap("paths", pathsMap)
        }
        if (!success) {
          val error = result["error"] as? String
          if (!error.isNullOrBlank()) {
            resultMap.putString("error", error)
          }
        }
        promise.resolve(resultMap)
      } catch (e: Exception) {
        android.util.Log.e(NAME, "ALIGNMENT_DETECT_FAILED: Alignment model detection failed: ${e.message}", e)
        promise.reject("ALIGNMENT_DETECT_FAILED", "Alignment model detection failed: ${e.message}", e)
      }
    }
  }

  override fun initializeEnhancement(
    instanceId: String,
    options: ReadableMap,
    promise: Promise
  ) {
    runOffModuleInit("enhancement:$instanceId", promise, "ENHANCEMENT_INIT_FAILED") { initPromise ->
      enhancementHelper.initializeEnhancement(
        instanceId,
        options,
        initPromise
      )
    }
  }

  override fun enhanceOfflineAudioBuffers(
    instanceId: String,
    audioInBufferId: String,
    audioOutBufferId: String,
    promise: Promise
  ) {
    runOffModuleThread("enhancement:$instanceId", promise, "ENHANCEMENT_FAILED") {
      enhancementHelper.enhanceOfflineAudioBuffers(instanceId, audioInBufferId, audioOutBufferId, promise)
    }
  }

  override fun enhancementSetVoiceSample(
    instanceId: String,
    bufferId: String,
    promise: Promise
  ) {
    runOffModuleThread("enhancement:$instanceId", promise, "ENHANCEMENT_FAILED") {
      enhancementHelper.setVoiceSample(instanceId, bufferId, promise)
    }
  }

  override fun getEnhancementSampleRate(instanceId: String, promise: Promise) {
    enhancementHelper.getSampleRate(instanceId, promise)
  }

  override fun destroyEnhancement(instanceId: String, promise: Promise) {
    runOffModuleThread("enhancement:$instanceId", promise, "ENHANCEMENT_DESTROY_FAILED") {
      enhancementHelper.destroyEnhancement(instanceId, promise)
    }
  }

  override fun initializeStreamingEnhancement(
    instanceId: String,
    options: ReadableMap,
    promise: Promise
  ) {
    runOffModuleInit("streamingEnhancement:$instanceId", promise, "ENHANCEMENT_INIT_FAILED") { initPromise ->
      enhancementHelper.initializeStreamingEnhancement(
        instanceId,
        options,
        initPromise
      )
    }
  }

  override fun destroyStreamingEnhancement(instanceId: String, promise: Promise) {
    runOffModuleThread("streamingEnhancement:$instanceId", promise, "ENHANCEMENT_DESTROY_FAILED") {
      enhancementHelper.unloadOnline(instanceId, promise)
    }
  }

  // ==================== Enhancement Pipeline ====================

  override fun startEnhancementPipeline(
    instanceId: String,
    inputBufferId: String,
    outputBufferId: String,
    promise: Promise
  ) {
    runOffModuleThread("streamingEnhancement:$instanceId", promise, "PIPELINE_FAILED") {
      enhancementHelper.startEnhancementPipeline(instanceId, inputBufferId, outputBufferId, promise)
    }
  }

  override fun startEnhancementOfflineLivePipeline(
    instanceId: String,
    audioInLiveBufferId: String,
    audioOutLiveBufferId: String,
    options: ReadableMap,
    promise: Promise
  ) {
    runOffModuleThread("enhancement:$instanceId", promise, "PIPELINE_FAILED") {
      enhancementHelper.startEnhancementOfflineLivePipeline(
        instanceId,
        audioInLiveBufferId,
        audioOutLiveBufferId,
        options,
        promise
      )
    }
  }

  override fun detectModel(
    modelDir: String,
    assetName: String?,
    quantization: String?,
    promise: Promise
  ) {
    runDetect(promise, "DETECT_FAILED") {
      try {
        val result = Companion.nativeDetectModel(modelDir, assetName, quantization)
        if (result == null) {
          promise.reject("DETECT_FAILED", "Unified model detection returned null")
          return@runDetect
        }
        promise.resolve(Companion.unifiedDetectHashMapToWritableMap(result))
      } catch (e: Exception) {
        promise.reject("DETECT_FAILED", "Unified model detection failed: ${e.message}", e)
      }
    }
  }

  override fun detectModelsBatch(inputs: ReadableArray, promise: Promise) {
    runDetect(promise, "DETECT_FAILED") {
      try {
        val nativeInputs = ArrayList<HashMap<String, String?>>()
        for (i in 0 until inputs.size()) {
          val entry = inputs.getMap(i) ?: continue
          val item = HashMap<String, String?>()
          if (entry.hasKey("modelDir") && !entry.isNull("modelDir")) {
            item["modelDir"] = entry.getString("modelDir")
          }
          if (entry.hasKey("assetName") && !entry.isNull("assetName")) {
            item["assetName"] = entry.getString("assetName")
          }
          if (entry.hasKey("quantization") && !entry.isNull("quantization")) {
            item["quantization"] = entry.getString("quantization")
          }
          nativeInputs.add(item)
        }
        @Suppress("UNCHECKED_CAST")
        val results = Companion.nativeDetectModelsBatch(nativeInputs)
          as? ArrayList<HashMap<String, Any?>>
          ?: arrayListOf()
        val out = Arguments.createArray()
        for (result in results) {
          out.pushMap(Companion.unifiedDetectHashMapToWritableMap(result))
        }
        promise.resolve(out)
      } catch (e: Exception) {
        promise.reject("DETECT_FAILED", "Unified batch model detection failed: ${e.message}", e)
      }
    }
  }

  override fun validateCustomModelPaths(
    category: String,
    modelType: String,
    paths: ReadableMap,
    promise: Promise
  ) {
    try {
      val pathMap = HashMap<String, String>()
      val iterator = paths.keySetIterator()
      while (iterator.hasNextKey()) {
        val key = iterator.nextKey()
        if (!paths.isNull(key)) {
          paths.getString(key)?.let { pathMap[key] = it }
        }
      }
      val result = Companion.validateCustomModelPathsNative(category, modelType, pathMap)
        ?: run {
          promise.reject("DETECT_VALIDATE_FAILED", "Custom model path validation returned null")
          return
        }
      promise.resolve(Companion.customValidationHashMapToWritableMap(result))
    } catch (e: Exception) {
      promise.reject(
        "DETECT_VALIDATE_FAILED",
        "Custom model path validation failed: ${e.message}",
        e
      )
    }
  }

  override fun getCustomModelPathRequirements(
    category: String,
    modelType: String,
    promise: Promise
  ) {
    try {
      val result = Companion.getCustomModelPathRequirementsNative(category, modelType)
        ?: run {
          promise.reject("DETECT_VALIDATE_FAILED", "Custom model path requirements returned null")
          return
        }
      promise.resolve(Companion.customPathRequirementsHashMapToWritableMap(result))
    } catch (e: Exception) {
      promise.reject(
        "DETECT_VALIDATE_FAILED",
        "Custom model path requirements failed: ${e.message}",
        e
      )
    }
  }

  // ==================== VAD Methods ====================

  override fun initializeVad(instanceId: String, options: ReadableMap, promise: Promise) {
    runOffModuleInit("vad:$instanceId", promise, "VAD_INIT_FAILED") { initPromise ->
      vadHelper.initializeVad(instanceId, options, initPromise)
    }
  }

  override fun detectVadModel(
    modelDir: String,
    assetName: String?,
    modelType: String?,
    quantization: String?,
    promise: Promise
  ) {
    runDetect(promise, "VAD_DETECT_FAILED") {
      vadHelper.detectVadModel(modelDir, assetName, modelType, quantization, promise)
    }
  }

  override fun detectPunctuationModel(
    modelDir: String,
    assetName: String?,
    modelType: String?,
    quantization: String?,
    promise: Promise
  ) {
    runDetect(promise, "PUNCTUATION_DETECT_FAILED") {
      punctuationHelper.detectPunctuationModel(modelDir, assetName, modelType, quantization, promise)
    }
  }

  override fun initializePunctuation(
    instanceId: String,
    options: ReadableMap,
    promise: Promise
  ) {
    runOffModuleInit("punctuation:$instanceId", promise, "PUNCTUATION_INIT_FAILED") { initPromise ->
      punctuationHelper.initializePunctuation(
        instanceId,
        options,
        initPromise
      )
    }
  }

  override fun punctuateOfflineTextBuffers(
    instanceId: String,
    textInBufferId: String,
    textOutBufferId: String,
    textInputNormalization: String?,
    promise: Promise
  ) {
    runOffModuleThread("punctuation:$instanceId", promise, "PUNCTUATION_FAILED") {
      punctuationHelper.punctuateOfflineTextBuffers(
        instanceId,
        textInBufferId,
        textOutBufferId,
        textInputNormalization,
        promise
      )
    }
  }

  override fun punctuateOfflineString(
    instanceId: String,
    plain: String,
    textOutBufferId: String,
    textInputNormalization: String?,
    promise: Promise
  ) {
    runOffModuleThread("punctuation:$instanceId", promise, "PUNCTUATION_FAILED") {
      punctuationHelper.punctuateOfflineString(
        instanceId,
        plain,
        textOutBufferId,
        textInputNormalization,
        promise
      )
    }
  }

  override fun destroyPunctuation(
    instanceId: String,
    promise: Promise
  ) {
    runOffModuleThread("punctuation:$instanceId", promise, "PUNCTUATION_DESTROY_FAILED") {
      punctuationHelper.destroyPunctuation(instanceId, promise)
    }
  }

  override fun initializeStreamingPunctuation(
    instanceId: String,
    options: ReadableMap,
    promise: Promise
  ) {
    runOffModuleInit("streamingPunctuation:$instanceId", promise, "PUNCTUATION_INIT_FAILED") { initPromise ->
      onlinePunctuationHelper.initializeStreamingPunctuation(
        instanceId,
        options,
        initPromise
      )
    }
  }

  override fun processStreamingPunctuationChunk(
    instanceId: String,
    text: String,
    textInputNormalization: String?,
    promise: Promise
  ) {
    runOffModuleThread("streamingPunctuation:$instanceId", promise, "PUNCTUATION_FAILED") {
      onlinePunctuationHelper.processStreamingPunctuationChunk(
        instanceId,
        text,
        textInputNormalization,
        promise
      )
    }
  }

  override fun destroyStreamingPunctuation(
    instanceId: String,
    promise: Promise
  ) {
    runOffModuleThread("streamingPunctuation:$instanceId", promise, "PUNCTUATION_DESTROY_FAILED") {
      onlinePunctuationHelper.destroyStreamingPunctuation(instanceId, promise)
    }
  }

  override fun startStreamingPunctuationPipeline(
    instanceId: String,
    inputBufferId: String,
    outputBufferId: String,
    textInputNormalization: String?,
    promise: Promise
  ) {
    runOffModuleThread("streamingPunctuation:$instanceId", promise, "PUNCTUATION_PIPELINE_FAILED") {
      onlinePunctuationHelper.startStreamingPunctuationPipeline(
        instanceId,
        inputBufferId,
        outputBufferId,
        textInputNormalization,
        promise
      )
    }
  }

  override fun startPunctuationOfflineLivePipeline(
    instanceId: String,
    textInLiveBufferId: String,
    textOutLiveBufferId: String,
    options: ReadableMap,
    promise: Promise,
  ) {
    runOffModuleThread("punctuation:$instanceId", promise, "PUNCTUATION_PIPELINE_FAILED") {
      offlinePunctuationLivePipelineHelper.startPunctuationOfflineLivePipeline(
        instanceId = instanceId,
        textInLiveBufferId = textInLiveBufferId,
        textOutLiveBufferId = textOutLiveBufferId,
        options = options,
        promise = promise,
      )
    }
  }

  override fun startVadPipeline(
    instanceId: String,
    audioInBufferId: String,
    segmentOutBufferId: String,
    options: ReadableMap?,
    promise: Promise
  ) {
    runOffModuleThread("vad:$instanceId", promise, "VAD_FAILED") {
      vadHelper.startVadPipeline(instanceId, audioInBufferId, segmentOutBufferId, options, promise)
    }
  }

  override fun runVadOffline(
    instanceId: String,
    audioInBufferId: String,
    segmentOutBufferId: String,
    options: ReadableMap?,
    promise: Promise
  ) {
    runOffModuleThread("vad:$instanceId", promise, "VAD_FAILED") {
      vadHelper.runVadOffline(instanceId, audioInBufferId, segmentOutBufferId, options, promise)
    }
  }

  override fun flushVad(pipelineId: String, promise: Promise) {
    runOffModuleThread("pipeline:$pipelineId", promise, "VAD_FAILED") {
      vadHelper.flushVad(pipelineId, promise)
    }
  }

  override fun resetVad(pipelineId: String, promise: Promise) {
    runOffModuleThread("pipeline:$pipelineId", promise, "VAD_FAILED") {
      vadHelper.resetVad(pipelineId, promise)
    }
  }

  override fun stopVadPipeline(pipelineId: String, promise: Promise) {
    runOffModuleThread("pipeline:$pipelineId", promise, "VAD_FAILED") {
      vadHelper.stopVadPipeline(pipelineId, promise)
    }
  }

  override fun getVadPipelineStatus(pipelineId: String, promise: Promise) {
    vadHelper.getVadPipelineStatus(pipelineId, promise)
  }

  override fun isVadSpeechDetected(instanceId: String, promise: Promise) {
    vadHelper.isVadSpeechDetected(instanceId, promise)
  }

  override fun destroyVad(instanceId: String, promise: Promise) {
    runOffModuleThread("vad:$instanceId", promise, "VAD_DESTROY_FAILED") {
      vadHelper.destroyVad(instanceId, promise)
    }
  }

  // ==================== Streaming Pipeline Control (generic) ====================

  override fun stopStreamingPipeline(pipelineId: String, promise: Promise) {
    runOffModuleThread("pipeline:$pipelineId", promise, "PIPELINE_STOP_FAILED") {
      try {
        StreamingPipelineRegistry.stop(pipelineId)
        StreamingPipelineRegistry.remove(pipelineId)
        promise.resolve(null)
      } catch (e: Exception) {
        promise.reject("PIPELINE_STOP_FAILED", e.message, e)
      }
    }
  }

  override fun flushStreamingPipeline(pipelineId: String, promise: Promise) {
    runOffModuleThread("pipeline:$pipelineId", promise, "PIPELINE_FLUSH_FAILED") {
      try {
        StreamingPipelineRegistry.flush(pipelineId).whenComplete { _, error ->
          if (error != null) {
            val code = when (error) {
              is PipelineNotFoundException -> "PIPELINE_NOT_FOUND"
              is PipelineNotRunningException -> error.code
              else -> "PIPELINE_FLUSH_FAILED"
            }
            // A failed pipeline that named a buffer (an output that went away) keeps it in userInfo.
            val buffer = (error as? PipelineNotRunningException)?.errorBuffer
            if (buffer != null) {
              promise.reject(code, error.message, error, com.sherpaonnx.livePipeline.StreamingPipelineEvents.errorBufferMap(buffer))
            } else {
              promise.reject(code, error.message, error)
            }
          } else {
            promise.resolve(null)
          }
        }
      } catch (e: Exception) {
        promise.reject("PIPELINE_FLUSH_FAILED", e.message, e)
      }
    }
  }

  override fun resetStreamingPipeline(pipelineId: String, promise: Promise) {
    runOffModuleThread("pipeline:$pipelineId", promise, "PIPELINE_RESET_FAILED") {
      try {
        StreamingPipelineRegistry.reset(pipelineId).whenComplete { _, error ->
          if (error != null) {
            val code = when (error) {
              is PipelineNotFoundException -> "PIPELINE_NOT_FOUND"
              is PipelineNotRunningException -> error.code
              else -> "PIPELINE_RESET_FAILED"
            }
            // A failed pipeline that named a buffer (an output that went away) keeps it in userInfo.
            val buffer = (error as? PipelineNotRunningException)?.errorBuffer
            if (buffer != null) {
              promise.reject(code, error.message, error, com.sherpaonnx.livePipeline.StreamingPipelineEvents.errorBufferMap(buffer))
            } else {
              promise.reject(code, error.message, error)
            }
          } else {
            promise.resolve(null)
          }
        }
      } catch (e: Exception) {
        promise.reject("PIPELINE_RESET_FAILED", e.message, e)
      }
    }
  }

  override fun getStreamingPipelineStatus(pipelineId: String, promise: Promise) {
    try {
      val status = StreamingPipelineRegistry.getStatus(pipelineId)
      if (status == null) {
        promise.reject("PIPELINE_NOT_FOUND", "Streaming pipeline '$pipelineId' not found")
        return
      }
      val map = Arguments.createMap().apply {
        putString("pipelineId", pipelineId)
        putBoolean("isRunning", status.isRunning)
        putDouble("chunksProcessed", status.chunksProcessed.toDouble())
        putDouble("unitsRead", status.unitsRead.toDouble())
        putDouble("unitsWritten", status.unitsWritten.toDouble())
        if (status.error != null) {
          putString("error", status.error)
        } else {
          putNull("error")
        }
        if (status.errorCode != null) putString("errorCode", status.errorCode)
        if (status.error != null) {
          status.errorBuffer?.let {
            putMap("errorBuffer", com.sherpaonnx.livePipeline.StreamingPipelineEvents.errorBufferMap(it))
          }
        }
      }
      promise.resolve(map)
    } catch (e: Exception) {
      promise.reject("PIPELINE_STATUS_FAILED", e.message, e)
    }
  }

  // ==================== File I/O ====================

  override fun copyFile(
    source: ReadableMap,
    destination: ReadableMap,
    overwrite: Boolean,
    createParentDirectories: Boolean,
    operationId: String,
    promise: Promise,
  ) {
    fileIOHelper.copyFile(source, destination, overwrite, createParentDirectories, operationId, promise)
  }

  override fun readText(source: ReadableMap, encoding: String, promise: Promise) {
    decodeExecutor.execute { fileIOHelper.readText(source, encoding, promise) }
  }

  override fun saveText(
    text: String,
    destination: ReadableMap,
    encoding: String,
    overwrite: Boolean,
    promise: Promise,
  ) {
    fileIOHelper.saveText(text, destination, encoding, overwrite, promise)
  }

  override fun shareFiles(
    sources: ReadableArray,
    options: ReadableMap,
    promise: Promise,
  ) {
    fileIOHelper.shareFiles(sources, options, promise)
  }

  override fun cancelFileIO(operationId: String, promise: Promise) {
    fileIOHelper.cancelFileIO(operationId, promise)
  }

  override fun configureFileIO(options: ReadableMap?, promise: Promise) {
    try {
      var maxBytes: Long? = null
      var maxAgeMs: Long? = null
      if (options != null && options.hasKey("noFdCache") && !options.isNull("noFdCache")) {
        val cache = options.getMap("noFdCache")
          ?: throw com.sherpaonnx.fileio.FileIOException(
            com.sherpaonnx.fileio.FileIOErrorCodes.INVALID_ARGUMENT,
            "noFdCache must be an object",
          )
        if (cache.hasKey("maxBytes") && !cache.isNull("maxBytes")) {
          val v = cache.getDouble("maxBytes")
          if (v <= 0.0 || v != kotlin.math.floor(v)) {
            throw com.sherpaonnx.fileio.FileIOException(
              com.sherpaonnx.fileio.FileIOErrorCodes.INVALID_ARGUMENT,
              "noFdCache.maxBytes must be an integer > 0",
            )
          }
          maxBytes = v.toLong()
        }
        if (cache.hasKey("maxAgeMs") && !cache.isNull("maxAgeMs")) {
          val v = cache.getDouble("maxAgeMs")
          if (v < 0.0 || v != kotlin.math.floor(v)) {
            throw com.sherpaonnx.fileio.FileIOException(
              com.sherpaonnx.fileio.FileIOErrorCodes.INVALID_ARGUMENT,
              "noFdCache.maxAgeMs must be an integer >= 0",
            )
          }
          maxAgeMs = v.toLong()
        }
      }
      fileIOHelper.configureNoFdCache(maxBytes, maxAgeMs)
      promise.resolve(null)
    } catch (e: com.sherpaonnx.fileio.FileIOException) {
      promise.reject(e.code, e.message, e)
    } catch (e: Exception) {
      promise.reject(
        com.sherpaonnx.fileio.FileIOErrorCodes.INVALID_ARGUMENT,
        e.message,
        e,
      )
    }
  }

  /**
   * List all model folders in the assets/models directory.
   * Scans the platform-specific model directory and returns folder names.
   */
  override fun listAssetModels(promise: Promise) {
    runDetect(promise, "LIST_MODELS_FAILED") {
      assetHelper.listAssetModels(promise)
    }
  }

  /**
   * List model folders under a specific filesystem path.
   */
  override fun listModelsAtPath(path: String, recursive: Boolean, promise: Promise) {
    runDetect(promise, "LIST_MODELS_FAILED") {
      assetHelper.listModelsAtPath(path, recursive, promise)
    }
  }

  override fun getAssetPackPath(packName: String, promise: Promise) {
    assetHelper.getAssetPackPath(packName, promise)
  }

  override fun listApkAssetPaths(assetPrefix: String, promise: Promise) {
    com.sherpaonnx.extraction.ApkAssetPathLister(reactApplicationContext, NAME)
      .listApkAssetPaths(assetPrefix, promise)
  }

  override fun fetchAssetPack(packName: String, promise: Promise) {
    assetHelper.fetchAssetPack(packName, promise)
  }

  override fun ensureAssetPackReady(
    packName: String,
    stallTimeoutMs: Double,
    promise: Promise,
  ) {
    assetHelper.ensureAssetPackReady(packName, stallTimeoutMs, promise)
  }

  override fun getAssetPackState(packName: String, promise: Promise) {
    assetHelper.getAssetPackState(packName, promise)
  }

  override fun removeAssetPack(packName: String, promise: Promise) {
    assetHelper.removeAssetPack(packName, promise)
  }

  override fun listOdrDeliverySnapshot(tag: String, promise: Promise) {
    val result = com.facebook.react.bridge.Arguments.createMap()
    result.putString("tag", tag)
    result.putNull("resolvedModelsPath")
    promise.resolve(result)
  }

  override fun extractArchiveFromAsset(
    assetPath: String,
    targetPath: String,
    force: Boolean,
    skipEntries: Double,
    operationId: String,
    showNotificationsEnabled: Boolean?,
    notificationTitle: String?,
    notificationText: String?,
    promise: Promise,
  ) {
    val notif = extractionNotificationOrNull(
      showNotificationsEnabled,
      notificationTitle,
      notificationText,
    )
    archiveHelper.extractFromAsset(
      reactApplicationContext,
      assetPath,
      targetPath,
      force,
      skipEntries.toInt(),
      operationId,
      promise,
      { bytes, total, percent, entryIndex ->
        emitExtractProgress(operationId, assetPath, bytes, total, percent, entryIndex)
      },
      notif,
    )
  }

  override fun readAssetFileAsUtf8(assetPath: String, promise: Promise) {
    // Validate assetPath to prevent path traversal: reject paths containing
    // "..", starting with "/" or "\", or containing backslashes.
    if (assetPath.contains("..") ||
        assetPath.startsWith("/") ||
        assetPath.startsWith("\\") ||
        assetPath.contains("\\")) {
      promise.reject("ASSETS_READ_FAILED", "Invalid asset path: $assetPath")
      return
    }
    try {
      val content = reactApplicationContext.assets.open(assetPath).bufferedReader().use { it.readText() }
      promise.resolve(content)
    } catch (e: Exception) {
      android.util.Log.e(NAME, "Failed to read asset $assetPath: ${e.message}", e)
      promise.reject("ASSETS_READ_FAILED", "Failed to read asset $assetPath: ${e.message}", e)
    }
  }

  companion object {
    const val NAME = "SherpaOnnx"

    private const val FINISHED_INGEST_RETENTION_MS = 10L * 60L * 1000L

    // Live buffers with a file ingest running: one ingest per buffer at a time (two would
    // interleave their chunks into one stream). Process-wide, like the native live registry the
    // ids belong to: after a JS reload the new module instance still sees an ingest of the old
    // one that has not stopped yet, and refuses a second ingest into that buffer.
    private val ingestingLiveBuffers = java.util.concurrent.ConcurrentHashMap.newKeySet<String>()

    @Volatile
    private var instance: SherpaOnnxModule? = null

    // Native JNI methods
    @JvmStatic
    private external fun nativeTestSherpaInit(): String

    @JvmStatic
    private external fun nativeInitDiagnostics(enabled: Boolean, installSignalHandler: Boolean)

    @JvmStatic
    private external fun nativeGetDiagnosticSnapshot(): String

    /** Debug-only OOM injection override; null clears. Returns false in release builds. */
    @JvmStatic
    private external fun nativeSetDebugOomInjection(spec: String?): Boolean

    /** Spec in effect (override, else system property); "" when off or in release builds. */
    @JvmStatic
    private external fun nativeGetDebugOomInjection(): String

    /** QNN runtime calls (ort/QnnRuntime.h): JSON results; the simulation setter returns whether it is compiled in. */
    @JvmStatic
    private external fun nativeProbeQnnRuntime(): String

    @JvmStatic
    private external fun nativePrepareQnnRuntime(skelDir: String?, nativeLibraryDir: String?): String

    @JvmStatic
    private external fun nativeSetQnnRuntimeSimulation(stage: String): Boolean

    /** The execution providers of this ONNX Runtime binary, lower case (`cpu`, `xnnpack`, ...; ort/ProviderProbe.h). */
    @JvmStatic
    private external fun nativeAvailableProviders(): Array<String>

    /**
     * The shared native provider probe (ort/ProviderProbe.h). `provider` is `<name>` or `<name>:<file>`,
     * `model` the bytes of the model to probe (null: the built-in model), `sdkInt` the device's API level.
     * Returns the result JSON (ProviderProbe.parse).
     */
    @JvmStatic
    private external fun nativeProbeProvider(provider: String, model: ByteArray?, sdkInt: Int): String?

    /** Model detection for STT: returns HashMap with success, error, detectedModels, modelType, paths (for Kotlin API config). */
    @JvmStatic
    private external fun nativeDetectSttModel(
      modelDir: String?,
      assetName: String?,
      modelType: String,
      quantization: String?,
      debug: Boolean
    ): HashMap<String, Any>?

    /**
     * Blocking TTS detect for non-bridge callers (system TTS service). Loads native libs if needed.
     */
    @JvmStatic
    fun detectTtsModelBlocking(
      modelDir: String,
      assetName: String?,
      modelType: String?,
      quantization: String? = null,
    ): HashMap<String, Any>? {
      SherpaOnnxNativeLoader.ensureLoaded()
      return nativeDetectTtsModel(modelDir, assetName, modelType ?: "auto", quantization)
    }

    /** Model detection for TTS: optional directory and/or asset name; returns HashMap (for Kotlin API config). */
    @JvmStatic
    private external fun nativeDetectTtsModel(
      modelDir: String,
      assetName: String?,
      modelType: String?,
      quantization: String?
    ): HashMap<String, Any>?

    /** Model detection for speech enhancement: optional directory and/or asset name. */
    @JvmStatic
    private external fun nativeDetectEnhancementModel(
      modelDir: String?,
      assetName: String?,
      modelType: String,
      quantization: String?
    ): HashMap<String, Any>?

    /** Model detection for source separation: Spleeter or UVR layout (offline only). */
    @JvmStatic
    private external fun nativeDetectSeparationModel(
      modelDir: String?,
      assetName: String?,
      modelType: String,
      quantization: String?
    ): HashMap<String, Any>?

    /** Model detection for speaker embedding: wespeaker / 3d-speaker / nemo (offline only). */
    @JvmStatic
    private external fun nativeDetectSpeakerEmbeddingModel(
      modelDir: String?,
      assetName: String?,
      modelType: String,
      quantization: String?
    ): HashMap<String, Any>?

    /** Model detection for diarization segmentation: pyannote / reverb (offline only). */
    @JvmStatic
    private external fun nativeDetectDiarizationModel(
      modelDir: String?,
      assetName: String?,
      modelType: String,
      quantization: String?
    ): HashMap<String, Any>?

    /** Model detection for Spoken Language Identification (SLID): Whisper multilingual. */
    @JvmStatic
    private external fun nativeDetectLanguageIdModel(
      modelDir: String?,
      assetName: String?,
      modelType: String,
      quantization: String?
    ): HashMap<String, Any>?

    /** Model detection for online keyword spotting transducers. */
    @JvmStatic
    private external fun nativeDetectKwsModel(
      modelDir: String?,
      assetName: String?,
      modelType: String,
      quantization: String?
    ): HashMap<String, Any>?

    /** Model detection for offline audio tagging (zipformer / CED). */
    @JvmStatic
    private external fun nativeDetectAudioTaggingModel(
      modelDir: String?,
      assetName: String?,
      modelType: String,
      quantization: String?
    ): HashMap<String, Any>?

    @JvmStatic
    private external fun nativeDetectVadModel(
      modelDir: String?,
      assetName: String?,
      modelType: String,
      quantization: String?
    ): HashMap<String, Any>?

    @JvmStatic
    private external fun nativeDetectPunctuationModel(
      modelDir: String?,
      assetName: String?,
      modelType: String,
      quantization: String?
    ): HashMap<String, Any>?

    /** Model detection for subtitles/alignment: returns HashMap with success, error, detectedModels, modelType, paths. */
    @JvmStatic
    private external fun nativeDetectAlignmentModel(modelDir: String, modelType: String, quantization: String?): HashMap<String, Any>?

    @JvmStatic
    private external fun nativeDetectModel(
      modelDir: String,
      assetName: String?,
      quantization: String?
    ): HashMap<String, Any?>?

    @JvmStatic
    private external fun nativeDetectModelsBatch(
      inputs: ArrayList<HashMap<String, String?>>
    ): ArrayList<HashMap<String, Any?>>

    @JvmStatic
    internal fun validateCustomModelPathsNative(
      category: String,
      modelType: String,
      paths: HashMap<String, String>
    ): HashMap<String, Any?>? =
      nativeValidateCustomModelPaths(category, modelType, paths)

    @JvmStatic
    internal fun getCustomModelPathRequirementsNative(
      category: String,
      modelType: String
    ): HashMap<String, Any?>? =
      nativeGetCustomModelPathRequirements(category, modelType)

    @JvmStatic
    private external fun nativeValidateCustomModelPaths(
      category: String,
      modelType: String,
      paths: HashMap<String, String>
    ): HashMap<String, Any?>?

    @JvmStatic
    private external fun nativeGetCustomModelPathRequirements(
      category: String,
      modelType: String
    ): HashMap<String, Any?>?

    /**
     * Native detect emits `{ iso6391Hint, id }` maps. Catalog chips read those
     * rows; casting them to String dropped Pocket/Supertonic curated hints.
     */
    @JvmStatic
    internal fun publicLanguageRowsToWritableArray(
      languages: ArrayList<*>?
    ): com.facebook.react.bridge.WritableArray? {
      if (languages.isNullOrEmpty()) {
        return null
      }
      val arr = Arguments.createArray()
      var count = 0
      for (entry in languages) {
        val row = entry as? HashMap<*, *> ?: continue
        val hint = (row["iso6391Hint"] as? String)?.trim().orEmpty()
        val id = (row["id"] as? String)?.trim().orEmpty()
        if (hint.isEmpty() && id.isEmpty()) {
          continue
        }
        val language = Arguments.createMap()
        language.putString("iso6391Hint", hint.ifEmpty { id })
        language.putString("id", id.ifEmpty { hint })
        arr.pushMap(language)
        count += 1
      }
      return if (count > 0) arr else null
    }

    @JvmStatic
    internal fun unifiedDetectHashMapToWritableMap(
      result: HashMap<String, Any?>
    ): com.facebook.react.bridge.WritableMap {
      val map = Arguments.createMap()
      map.putBoolean("matched", result["matched"] as? Boolean ?: false)
      map.putBoolean("success", result["success"] as? Boolean ?: false)
      map.putBoolean("isStreaming", result["isStreaming"] as? Boolean ?: false)
      val isHardwareSpecificUnsupported = result["isHardwareSpecificUnsupported"] as? Boolean ?: false
      if (isHardwareSpecificUnsupported) {
        map.putBoolean("isHardwareSpecificUnsupported", true)
      }
      val category = result["category"] as? String
      if (!category.isNullOrBlank()) map.putString("category", category)
      val modelType = result["modelType"] as? String
      if (!modelType.isNullOrBlank()) map.putString("modelType", modelType)
      val error = result["error"] as? String
      if (!error.isNullOrBlank()) map.putString("error", error)
      val quantization = result["quantization"] as? String
      if (!quantization.isNullOrBlank()) map.putString("quantization", quantization)
      val sizeTier = result["sizeTier"] as? String
      if (!sizeTier.isNullOrBlank()) map.putString("sizeTier", sizeTier)

      val modelsArray = Arguments.createArray()
      @Suppress("UNCHECKED_CAST")
      val detectedModels = result["detectedModels"] as? ArrayList<HashMap<String, String>> ?: arrayListOf()
      for (entry in detectedModels) {
        val m = Arguments.createMap()
        m.putString("type", entry["type"] ?: "")
        m.putString("modelDir", entry["modelDir"] ?: "")
        modelsArray.pushMap(m)
      }
      map.putArray("detectedModels", modelsArray)

      publicLanguageRowsToWritableArray(result["languages"] as? ArrayList<*>)?.let { rows ->
        map.putArray("languages", rows)
      }

      val detectionSources = result["detectionSources"] as? ArrayList<*>
      if (!detectionSources.isNullOrEmpty()) {
        val arr = Arguments.createArray()
        for (entry in detectionSources) {
          val value = entry as? String
          if (!value.isNullOrBlank()) arr.pushString(value)
        }
        map.putArray("detectionSources", arr)
      }

      (result["qnn"] as? HashMap<*, *>)?.let { values ->
        val qnn = Arguments.createMap()
        for ((k, v) in values) {
          if (k is String && v is String && v.isNotBlank()) qnn.putString(k, v)
        }
        map.putMap("qnn", qnn)
      }

      return map
    }

    @JvmStatic
    internal fun customValidationHashMapToWritableMap(
      result: HashMap<String, Any?>
    ): com.facebook.react.bridge.WritableMap {
      val map = Arguments.createMap()
      map.putBoolean("ok", result["ok"] as? Boolean ?: false)
      val error = result["error"] as? String
      if (!error.isNullOrBlank()) map.putString("error", error)
      @Suppress("UNCHECKED_CAST")
      val missing = result["missingRequired"] as? ArrayList<String>
      if (!missing.isNullOrEmpty()) {
        val arr = Arguments.createArray()
        for (entry in missing) {
          arr.pushString(entry)
        }
        map.putArray("missingRequired", arr)
      }
      return map
    }

    @JvmStatic
    internal fun customPathRequirementsHashMapToWritableMap(
      result: HashMap<String, Any?>
    ): com.facebook.react.bridge.WritableMap {
      val map = Arguments.createMap()
      @Suppress("UNCHECKED_CAST")
      val fields = result["fields"] as? ArrayList<HashMap<String, Any?>>
      if (!fields.isNullOrEmpty()) {
        val arr = Arguments.createArray()
        for (entry in fields) {
          val key = entry["key"] as? String ?: continue
          val fieldMap = Arguments.createMap()
          fieldMap.putString("key", key)
          fieldMap.putBoolean("required", entry["required"] as? Boolean ?: false)
          val kind = entry["kind"] as? String
          fieldMap.putString("kind", if (kind == "dir") "dir" else "file")
          arr.pushMap(fieldMap)
        }
        map.putArray("fields", arr)
      }
      return map
    }

    // -- AudioEncodeSession JNI --
    @JvmStatic
    private external fun nativeEncodeSessionCreate(
      outputPath: String, format: String,
      inputSampleRate: Int, inputChannelCount: Int,
      outputSampleRateHz: Int, bitrate: Int, quality: Int,
      totalFramesEstimate: Long,
      cancelFlagPtr: Long
    ): Long

    @JvmStatic
    private external fun nativeEncodeSessionLastCreateError(): String

    @JvmStatic
    private external fun nativeEncodeSessionLastCreateErrorCode(): String

    @JvmStatic
    internal fun encodeSessionCreateFailure(): com.sherpaonnx.errors.NativeCodedException {
      val detail = nativeEncodeSessionLastCreateError().trim()
      val nativeCode = nativeEncodeSessionLastCreateErrorCode().trim()
      val message = if (detail.isNotEmpty()) detail else "Failed to create encode session"
      val code = if (nativeCode == "AUDIO_FILE_WRITE_FAILED") "AUDIO_SAVE_FILE_WRITE_FAILED"
      else "AUDIO_SAVE_ENCODE_FAILED"
      return com.sherpaonnx.errors.NativeCodedException(code, message)
    }

    @JvmStatic
    private external fun nativeEncodeSessionFeedChunk(
      sessionPtr: Long, samples: FloatArray, frameCount: Int
    )

    @JvmStatic
    private external fun nativeEncodeSessionFinish(
      sessionPtr: Long
    )

    @JvmStatic
    private external fun nativeEncodeSessionRelease(
      sessionPtr: Long
    )

    /** Probe duration: returns long[2]{durationUs, isExact}. */
    @JvmStatic
    external fun nativeProbeFileDuration(
      path: String?,
      inputFd: Int,
    ): LongArray?

    /** Container probe: returns HashMap{inputFormatName, codecName}. */
    @JvmStatic
    external fun nativeProbeFileContainer(
      path: String?,
      inputFd: Int,
    ): HashMap<String, String>?

    /** Batch decode: returns HashMap{samples: FloatArray, sourceSampleRate: Int, sourceChannels: Int, totalFramesDecoded: Long}. */
    @JvmStatic
    external fun nativeDecodeFileToBuffer(
      path: String?,
      inputFd: Int,
      targetSampleRate: Int,
      forceMono: Boolean,
      chunkSize: Int,
      cancelFlagPtr: Long
    ): HashMap<String, Any>?

    /** Streaming decode to raw .f32 file: returns HashMap{outputPath: String, numSamples: Long, sourceSampleRate: Int, sourceChannels: Int, outputChannels: Int}. */
    @JvmStatic
    external fun nativeDecodeFileToMmapFile(
      path: String?,
      inputFd: Int,
      targetSampleRate: Int,
      forceMono: Boolean,
      chunkSize: Int,
      allowDemuxerAutoProbe: Boolean,
      cancelFlagPtr: Long,
      outputPath: String,
      progressCallback: Any?,
    ): HashMap<String, Any>?

    /** Streaming decode: delivers chunks via callback. Returns HashMap{sourceSampleRate, sourceChannels, totalFramesDecoded}. */
    @JvmStatic
    external fun nativeDecodeFileStreaming(
      path: String?,
      inputFd: Int,
      targetSampleRate: Int,
      forceMono: Boolean,
      chunkSize: Int,
      allowDemuxerAutoProbe: Boolean,
      cancelFlagPtr: Long,
      chunkCallback: Any,
      progressCallback: Any?
    ): HashMap<String, Any>?

    /** Create a shared C++ visualization accumulator for chunked processing. */
    @JvmStatic
    external fun nativeCreateVisualizationAccumulator(
      sampleRate: Int,
      barCount: Int,
      minHz: Double,
      maxHz: Double,
      fftSize: Int,
      hopSize: Int,
      aggregateMode: Int,
      includeTimeline: Boolean,
      frameCount: Int,
      frameDurationUs: Double,
      maxAnalysisDurationUs: Double,
      levelsMaxStftFrames: Int,
    ): Long

    @JvmStatic
    external fun nativeSetVisualizationExpectedTotalSamples(
      accumulatorPtr: Long,
      totalSamples: Long,
    )

    @JvmStatic
    external fun nativeAttachVisualizationProgressCallback(
      accumulatorPtr: Long,
      progressCallback: VisualizationProgressCallback,
    )

    /** Feed mono float32 samples into a visualization accumulator. */
    @JvmStatic
    external fun nativeFeedVisualizationAccumulator(
      accumulatorPtr: Long,
      samples: FloatArray,
      sampleCount: Int,
    )

    @JvmStatic
    external fun nativeIsVisualizationAnalysisCapReached(accumulatorPtr: Long): Boolean

    /** Finalize and get visualization profile HashMap{sampleRate,durationUs,barCount,levels,frameCount,frameDurationUs,framesTransferId?}. */
    @JvmStatic
    external fun nativeFinishVisualizationAccumulator(
      accumulatorPtr: Long,
    ): HashMap<String, Any>?

    /** Release visualization accumulator pointer. */
    @JvmStatic
    external fun nativeReleaseVisualizationAccumulator(
      accumulatorPtr: Long,
    )

    /** Encode a visualization profile to sherpa_viz_v1 bytes. */
    @JvmStatic
    external fun nativeEncodeVisualizationSidecar(
      sampleRate: Int,
      durationUs: Long,
      barCount: Int,
      levels: FloatArray,
      frameCount: Int,
      frameDurationUs: Double,
      frames: FloatArray?,
      includeFrames: Boolean,
    ): ByteArray

    /** Decode sherpa_viz_v1 bytes to a visualization profile HashMap. */
    @JvmStatic
    external fun nativeDecodeVisualizationSidecar(
      bytes: ByteArray,
      strict: Boolean,
    ): HashMap<String, Any>?

    /** Compute visualization profile directly from a file source (path/fd) in native C++. */
    @JvmStatic
    external fun nativeComputeVisualizationProfileFromFile(
      path: String?,
      inputFd: Int,
      targetSampleRate: Int,
      forceMono: Boolean,
      chunkSize: Int,
      allowDemuxerAutoProbe: Boolean,
      barCount: Int,
      minHz: Double,
      maxHz: Double,
      fftSize: Int,
      hopSize: Int,
      aggregateMode: Int,
      includeTimeline: Boolean,
      frameCount: Int,
      frameDurationUs: Double,
      maxAnalysisDurationUs: Double,
      levelsMaxStftFrames: Int,
      progressCallback: VisualizationProgressCallback?,
    ): HashMap<String, Any>?

    /** Allocate a native std::atomic<bool> cancel flag. Returns a pointer as Long. */
    @JvmStatic
    external fun nativeAllocateCancelFlag(): Long

    /** Set a native cancel flag to the given value. */
    @JvmStatic
    external fun nativeSetCancelFlag(ptr: Long, value: Boolean)

    /** Free a previously allocated native cancel flag. */
    @JvmStatic
    external fun nativeFreeCancelFlag(ptr: Long)
  }
}
