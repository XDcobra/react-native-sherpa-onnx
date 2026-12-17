package com.sherpaonnx.segment.pipeline

import com.sherpaonnx.common.SpoolingMode
import com.facebook.react.bridge.Arguments
import com.facebook.react.bridge.WritableMap
import org.json.JSONObject
import java.util.concurrent.CopyOnWriteArrayList
import java.util.concurrent.atomic.AtomicInteger

/**
 * Thin handle over shared C++ SegLiveEntry (window / cursors / spool SoT).
 * Kotlin keeps wake signals for pipeline workers that read through native cursors.
 */
class LiveSegmentEntry(
  val bufferId: String,
  val sourceAudioBufferId: String? = null,
  private val maxSegments: Int = 4096,
  private val spoolingMode: SpoolingMode = SpoolingMode.ON,
  private val spoolPath: String? = null,
  private val spoolTemporary: Boolean = true,
  @Suppress("UNUSED_PARAMETER") private val spoolThresholdBytes: Long = 0,
) {
  data class CommittedSegment(
    val segmentId: String,
    val segmentIndex: Int,
    val record: SegmentRecord,
  )

  companion object {
    private val ALLOWED_KINDS = setOf("speech", "alignment", "diarization")

    fun wrap(bufferId: String): LiveSegmentEntry? {
      if (!SegmentBufferNative.nativeIsLive(bufferId)) return null
      return LiveSegmentEntry(bufferId = bufferId)
    }
  }

  /** GONE: the id is no longer a live segment buffer (released). */
  enum class State { RECORDING, FINISHED, GONE }

  val state: State
    get() =
      when (SegmentBufferNative.nativeLiveState(bufferId)) {
        1 -> State.FINISHED
        0 -> State.RECORDING
        else -> State.GONE
      }

  private val commitWakeListeners =
    CopyOnWriteArrayList<Pair<Int, () -> Unit>>()
  private val nextCommitWakeListenerToken = AtomicInteger(0)

  fun appendSegment(
    kind: String,
    sourceAudioBufferId: String,
    startSample: Int,
    endSample: Int,
    sampleRate: Int,
    durationUs: Long?,
    confidence: Double?,
    payloadJson: String?,
    annotationReason: String? = null,
    annotationSource: String? = null,
    annotationCreatedAtMs: Long? = null,
    forceEmitAppendedEvent: Boolean = false,
  ): Pair<String, Int> {
    val normalizedKind = kind.trim().ifEmpty { "speech" }
    if (!ALLOWED_KINDS.contains(normalizedKind)) {
      throw SegmentPipelineException(
        SegmentErrorCodes.INVALID_ARGUMENT,
        "kind must be one of speech, alignment, or diarization; received $kind",
      )
    }
    val effectiveDurationUs =
      durationUs ?: SegmentRecord.framesToUs((endSample - startSample).toLong(), sampleRate)
    val outIds = arrayOfNulls<String>(2)
    // A failure throws with the native code: SEGMENT_BUFFER_NOT_FOUND (released),
    // SEGMENT_ALREADY_FINALIZED, SEGMENT_INVALID_ARGUMENT, SEGMENT_SPOOL_*.
    segmentNative {
      SegmentBufferNative.nativeAppendSegment(
        bufferId,
        normalizedKind,
        sourceAudioBufferId,
        startSample,
        endSample,
        sampleRate,
        effectiveDurationUs,
        confidence != null,
        confidence ?: 0.0,
        payloadJson,
        annotationReason,
        annotationSource,
        annotationCreatedAtMs ?: if (annotationReason != null && annotationSource != null) {
          System.currentTimeMillis()
        } else {
          0L
        },
        forceEmitAppendedEvent,
        outIds,
      )
    }
    val segmentId = outIds[0] ?: ""
    val segmentIndex = outIds[1]?.toIntOrNull() ?: -1
    for ((_, wake) in commitWakeListeners) wake()
    return Pair(segmentId, segmentIndex)
  }

  fun finalize_() {
    segmentNative { SegmentBufferNative.nativeFinalizeLive(bufferId) }
  }

  fun snapshotWindow(): List<SegmentRecord> {
    val json =
      SegmentBufferNative.nativeLiveSnapshotJson(bufferId, "windowSnapshot")
        ?: return emptyList()
    return OfflineSegmentEntry.segmentsFromJson(json)
  }

  fun snapshotFullIfSpooled(): List<SegmentRecord> {
    val json =
      SegmentBufferNative.nativeLiveSnapshotJson(bufferId, "fullIfSpooled")
        ?: throw SegmentPipelineException(
          SegmentErrorCodes.SPOOL_UNAVAILABLE,
          "Segment spool unavailable for $bufferId",
        )
    return OfflineSegmentEntry.segmentsFromJson(json)
  }

  fun getSegments(startIndex: Int, maxCount: Int): List<SegmentRecord> {
    if (startIndex < 0 || maxCount < 0) {
      throw SegmentPipelineException(
        SegmentErrorCodes.SLICE_INVALID,
        "Invalid segment slice range start=$startIndex maxCount=$maxCount",
      )
    }
    val json =
      SegmentBufferNative.nativeLiveSegmentsSlice(bufferId, startIndex, maxCount)
        ?: return emptyList()
    return OfflineSegmentEntry.segmentsFromJson(json)
  }

  fun createSegmentCursor(): Int {
    val cursorId = SegmentBufferNative.nativeCreateSegmentCursor(bufferId)
    if (cursorId < 0) {
      throw SegmentPipelineException(
        SegmentErrorCodes.INVALID_STATE,
        "createSegmentCursor failed for $bufferId",
      )
    }
    return cursorId
  }

  /**
   * Drain via C SegLiveEntry cursor. Unknown cursor → empty list (C semantics; former Kotlin threw).
   */
  fun drainSegments(cursorId: Int, maxCount: Int): List<CommittedSegment> {
    if (maxCount <= 0) return emptyList()
    val json = SegmentBufferNative.nativeDrainSegments(bufferId, cursorId, maxCount) ?: return emptyList()
    return parseDrainJson(json)
  }

  fun releaseSegmentCursor(cursorId: Int) {
    SegmentBufferNative.nativeReleaseSegmentCursor(bufferId, cursorId)
  }

  fun addCommitWakeListener(listener: () -> Unit): Int {
    val token = nextCommitWakeListenerToken.getAndIncrement()
    commitWakeListeners.add(Pair(token, listener))
    return token
  }

  fun removeCommitWakeListener(token: Int) {
    commitWakeListeners.removeAll { it.first == token }
  }

  fun segmentCount(): Int {
    val n = SegmentBufferNative.nativeLiveSegmentCount(bufferId)
    return if (n >= 0) n else 0
  }

  fun release() {
    SegmentBufferNative.nativeRelease(bufferId)
    commitWakeListeners.clear()
  }

  fun toWritableMap(): WritableMap {
    val map = Arguments.createMap()
    map.putString("bufferId", bufferId)
    map.putString("kind", "liveSegmentBuffer")
    map.putString("state", if (state == State.FINISHED) "finished" else "recording")
    map.putInt("segmentCount", segmentCount())
    val total = SegmentBufferNative.nativeLiveTotalSegmentsWritten(bufferId)
    map.putDouble("totalSegmentsWritten", if (total >= 0) total.toDouble() else 0.0)
    if (!sourceAudioBufferId.isNullOrEmpty()) {
      map.putString("sourceAudioBufferId", sourceAudioBufferId)
    }
    map.putString("spoolMode", spoolingMode.rawValue())
    map.putBoolean("spoolEnabled", spoolingMode != SpoolingMode.OFF)
    map.putBoolean("spoolReady", spoolingMode != SpoolingMode.OFF)
    map.putDouble("spoolBytes", 0.0)
    if (!spoolPath.isNullOrEmpty()) {
      map.putString("spoolPath", spoolPath)
    }
    return map
  }

  private fun parseDrainJson(json: String): List<CommittedSegment> {
    val root = JSONObject(json)
    val startIndex = root.optInt("startIndex", -1)
    val records = OfflineSegmentEntry.segmentsFromJson(json)
    if (records.isEmpty() || startIndex < 0) return emptyList()
    val out = ArrayList<CommittedSegment>(records.size)
    for (i in records.indices) {
      val record = records[i]
      out.add(
        CommittedSegment(
          segmentId = record.id,
          segmentIndex = startIndex + i,
          record = record,
        ),
      )
    }
    return out
  }
}
