package com.sherpaonnx.reader

import com.sherpaonnx.reader.ReaderRows.Row
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertSame
import org.junit.Assert.assertTrue
import org.junit.Test

class ReaderRowsTest {
  @Test
  fun resetAndReloadDropTheOldBlockAndSectionIndices() {
    var data = ReaderRows.build(
      snapshot = 1L,
      blockTable = block(type = 0) + block(type = 1, section = 1),
      sectionTable = intArrayOf(0, 1, 1, 1),
      plan = intArrayOf(0, 0, 0, 0, 1, 1, 1, 0),
      blockId = { if (it == 0) "removed" else "kept" },
      sectionId = { "section-$it" },
      appendInserts = { _, _, _ -> },
    )
    val old = data
    assertEquals(1, old.rowOfBlock(1))
    assertEquals(1, old.blockSection(1))
    assertEquals(1, old.sectionFirstBlock(1))

    data = ReaderRows.rebuildRows(
      handle = 0L,
      loadRows = { error("Reset must skip native row loading") },
      dispatchError = { _, _ -> error("Reset is valid") },
    )
    assertEquals(0L, data.snapshot)
    assertTrue(data.rows.isEmpty())
    assertEquals(0, data.blockCount)
    assertEquals(0, data.sectionCount)
    assertEquals(-1, data.rowOfBlock(1))

    data = ReaderRows.build(
      snapshot = 2L,
      blockTable = block(type = 2),
      sectionTable = intArrayOf(0, 1),
      plan = intArrayOf(0, 0, 0, 0),
      blockId = { "kept" },
      sectionId = { "new-section" },
      appendInserts = { _, _, _ -> },
    )
    val row = data.rows.single() as Row.Block
    assertEquals("kept", row.id)
    assertEquals(2, data.blockType(row.index))
    assertEquals(0, data.rowOfBlock(row.index))
    assertEquals(-1, data.rowOfBlock(1))
    assertTrue(old.hasSameBlockMetadata(0, old))
    assertFalse(old.hasSameBlockMetadata(0, data))
    assertEquals(2, old.rows.size)
    assertEquals(1, old.blockType(1))
  }

  @Test
  fun coveredBlocksUseThePageRowEvenWithInsertsAndAnEmptySection() {
    val data = ReaderRows.build(
      snapshot = 1L,
      blockTable = block(type = 4) + block(type = 0),
      sectionTable = intArrayOf(0, 2, 2, 0),
      plan = intArrayOf(0, 0, 1, 1),
      blockId = { "block-$it" },
      sectionId = { "section-$it" },
    ) { kind, target, rows ->
      if ((kind == "beforeBlock" && target == "block-1") || kind == "sectionEnd") {
        rows += Row.Insert(target)
      }
    }
    assertEquals(
      listOf(
        Row.Insert("block-1"),
        Row.Block("block-0", 0, 0, 1, true),
        Row.Insert("section-0"),
        Row.Insert("section-1"),
      ),
      data.rows,
    )
    assertEquals(1, data.rowOfBlock(0))
    assertEquals(1, data.rowOfBlock(1))
    assertEquals(4, data.blockType((data.rows[1] as Row.Block).index))
    assertEquals(0, data.sectionBlockCount(1))
  }

  @Test
  fun malformedPlansReportOnceAndDiscardPartialRows() {
    fun verify(plan: IntArray, missingId: Boolean = false) {
      val errors = mutableListOf<Pair<String, String>>()
      val result = ReaderRows.rebuildRows(
        handle = 1L,
        loadRows = { snapshot ->
          ReaderRows.build(
            snapshot,
            blockTable = block(type = 0) + block(type = 0),
            sectionTable = intArrayOf(0, 2),
            plan = plan,
            blockId = { if (missingId && it == 1) null else "block-$it" },
            sectionId = { "section-$it" },
            appendInserts = { _, _, _ -> },
          )
        },
        dispatchError = { code, message -> errors += code to message },
      )
      assertSame(ReaderRows.EMPTY, result)
      assertEquals(listOf("READER_INVALID_ARGUMENT" to "Invalid reader row plan"), errors)
    }

    verify(intArrayOf(0, 0, 0, 0, 1, 1, 1))
    verify(intArrayOf(0, 0, 0, 0, 0, 1, 1, 0))
    verify(intArrayOf(0, 0, 0, 0, 1, 1, Int.MAX_VALUE, 0))
    verify(intArrayOf(0, 0, 0, 0, 1, 1, 1, 0), missingId = true)
  }

  private fun block(type: Int, section: Int = 0) = intArrayOf(type, 0, section, -1, 0, 0, 0)
}
