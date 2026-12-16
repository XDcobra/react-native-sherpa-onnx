package com.sherpaonnx.text.pipeline

import org.junit.Assert.assertEquals
import org.junit.Test
import java.io.File
import java.nio.charset.StandardCharsets
import java.util.zip.CRC32
import java.nio.ByteBuffer
import java.nio.ByteOrder

/**
 * Regression tests for streaming STT → `fullIfSpooled` replay (checkpoint + journal).
 *
 * Bug class: [TextSpoolReplay.RECORD_PARTIAL_SET] carried only the unstable partial
 * window (~288 chars) and replaced a longer checkpoint (~1048 chars) during replay.
 */
class TextSpoolReplayTest {

  @Test
  fun partialRemainder_stripsAlreadyCommittedPrefix() {
    val remainder = TextSpoolReplay.partialRemainderFromCurrentText(
      currentText = "hello world again",
      lastCommittedSegmentText = "hello world",
    )
    assertEquals(" again", remainder)
  }

  @Test
  fun snapshotFullText_avoidsDoubleCountingCommittedTailInPartial() {
    val snapshot = TextSpoolReplay.snapshotFullText(
      committedSegmentText = "segment one segment two",
      currentText = "segment two partial tail",
      lastCommittedSegmentText = "segment two",
    )
    assertEquals("segment one segment two partial tail", snapshot)
  }

  @Test
  fun applyJournalRecord_partialSet_doesNotShrinkTranscript() {
    val checkpoint =
      "committed segments text that is much longer than any single partial hypothesis"
    val shortPartial = "partial only"

    val replayed = TextSpoolReplay.applyJournalRecord(
      checkpoint,
      TextSpoolReplay.RECORD_PARTIAL_SET,
      shortPartial,
    )

    assertEquals(checkpoint, replayed)
  }

  @Test
  fun applyJournalRecord_partialSet_replacesWhenPayloadIsLonger() {
    val baseline = "short"
    val longer = "short extended partial"

    val replayed = TextSpoolReplay.applyJournalRecord(
      baseline,
      TextSpoolReplay.RECORD_PARTIAL_SET,
      longer,
    )

    assertEquals(longer, replayed)
  }

  @Test
  fun applyJournalRecord_segmentCommit_appendsCommittedText() {
    val replayed = TextSpoolReplay.applyJournalRecord(
      "prefix",
      TextSpoolReplay.RECORD_SEGMENT_COMMIT,
      """{"text":" next"}""",
    )
    assertEquals("prefix next", replayed)
  }

  @Test
  fun replayFullText_matchesStreamingSttRegressionScenario() {
    val committed =
      "'S NEW MARK HOW IS YOUR NEW JOB GOING TO BE HONEST I CAN'T COMPLAIN " +
        "I REALLY LOVE THE COMPANY THAT I AM WORKING FOR MY CO WORKERS ARE ALL REALLY FRIENDLY"
    val shortPartial =
      "HOW IS YOUR NEW JOB GOING TO BE HONEST I CAN'T COMPLAIN"

    val checkpointPayload = TextSpoolReplay.buildCheckpointPayload(
      fullText = committed,
      totalCharsWritten = committed.length.toLong(),
      revision = 42,
    )

    val replayed = TextSpoolReplay.replayFullTextFromCheckpointAndJournal(
      checkpointPayload,
      listOf(
        TextSpoolJournalRecord(TextSpoolReplay.RECORD_PARTIAL_SET, shortPartial),
      ),
    )

    assertEquals(committed.length.toLong(), replayed.length.toLong())
    assertEquals(committed, replayed)
  }

  @Test
  fun replayFullText_readsCheckpointAndJournalFromDisk() {
    val dir = kotlin.io.path.createTempDirectory("txt_spool_replay_test_").toFile()
    val basePath = File(dir, "spool").absolutePath
    val committed = "alpha bravo charlie delta"
    val checkpointPayload = TextSpoolReplay.buildCheckpointPayload(
      fullText = committed,
      totalCharsWritten = committed.length.toLong(),
      revision = 1,
    )
    writeCheckpointFile("$basePath.txtc", checkpointPayload)
    writeJournalRecord(
      "$basePath.txtj",
      TextSpoolReplay.RECORD_PARTIAL_SET,
      "partial",
    )

    val replayed = TextSpoolReplay.replayFullTextFromCheckpointAndJournal(
      readCheckpoint("$basePath.txtc"),
      readJournal("$basePath.txtj"),
    )

    assertEquals(committed, replayed)
    dir.deleteRecursively()
  }

  // Test-local TXT2 reader: the production reader moved into the shared C++ TextRegistry,
  // so the on-disk format is parsed here to keep exercising TextSpoolReplay against it.
  private fun readRecords(path: String): List<Triple<Int, Int, String>> {
    val f = File(path)
    if (!f.exists()) return emptyList()
    val bytes = f.readBytes()
    var pos = 0
    val out = ArrayList<Triple<Int, Int, String>>()
    while (pos < bytes.size) {
      val bb = ByteBuffer.wrap(bytes, pos, 16).order(ByteOrder.LITTLE_ENDIAN)
      val magic = bb.int
      val version = bb.short.toInt()
      val type = bb.short.toInt()
      val length = bb.int
      val checksum = bb.int
      require(magic == 0x32545854 && version == 2 && length >= 0) { "bad TXT2 record" }
      val payload = bytes.copyOfRange(pos + 16, pos + 16 + length)
      require(CRC32().apply { update(payload) }.value.toInt() == checksum) { "bad checksum" }
      out.add(Triple(type, length, String(payload, StandardCharsets.UTF_8)))
      pos += 16 + length
    }
    return out
  }

  private fun readCheckpoint(path: String): String? =
    readRecords(path).firstOrNull { it.first == 4 }?.third

  private fun readJournal(path: String): List<TextSpoolJournalRecord> =
    readRecords(path).map { TextSpoolJournalRecord(it.first, it.third) }

  private fun writeCheckpointFile(path: String, payload: String) {
    val payloadBytes = payload.toByteArray(StandardCharsets.UTF_8)
    val checksum = CRC32().apply { update(payloadBytes) }.value.toInt()
    val header = ByteBuffer
      .allocate(16)
      .order(ByteOrder.LITTLE_ENDIAN)
      .putInt(0x32545854)
      .putShort(2)
      .putShort(4)
      .putInt(payloadBytes.size)
      .putInt(checksum)
      .array()
    File(path).outputStream().use { out ->
      out.write(header)
      out.write(payloadBytes)
    }
  }

  private fun writeJournalRecord(path: String, recordType: Int, payload: String) {
    val payloadBytes = payload.toByteArray(StandardCharsets.UTF_8)
    val checksum = CRC32().apply { update(payloadBytes) }.value.toInt()
    val header = ByteBuffer
      .allocate(16)
      .order(ByteOrder.LITTLE_ENDIAN)
      .putInt(0x32545854)
      .putShort(2)
      .putShort(recordType.toShort())
      .putInt(payloadBytes.size)
      .putInt(checksum)
      .array()
    File(path).outputStream().use { out ->
      out.write(header)
      out.write(payloadBytes)
    }
  }
}
