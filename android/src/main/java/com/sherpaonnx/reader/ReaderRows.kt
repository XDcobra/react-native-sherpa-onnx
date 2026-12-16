package com.sherpaonnx.reader

/** A row plan and the native tables its indices refer to, published together on the UI thread. */
internal class ReaderRows private constructor(
  val snapshot: Long,
  private val blockTable: IntArray,
  private val sectionTable: IntArray,
  val rows: List<Row>,
  private val rowByBlock: IntArray,
) {
  sealed class Row {
    /** Shows [index] and represents the blocks in [coverFirst] through [coverLast]. */
    data class Block(
      val id: String,
      val index: Int,
      val coverFirst: Int,
      val coverLast: Int,
      val page: Boolean,
    ) : Row()

    data class Insert(val key: String) : Row()
  }

  val blockCount: Int get() = blockTable.size / BLOCK_STRIDE
  val sectionCount: Int get() = sectionTable.size / 2

  fun blockType(i: Int) = blockTable[i * BLOCK_STRIDE]
  fun blockLevel(i: Int) = blockTable[i * BLOCK_STRIDE + 1]
  fun blockSection(i: Int) = blockTable[i * BLOCK_STRIDE + 2]
  fun blockFrame(i: Int) = blockTable[i * BLOCK_STRIDE + 3]
  fun blockWidth(i: Int) = blockTable[i * BLOCK_STRIDE + 4]
  fun blockHeight(i: Int) = blockTable[i * BLOCK_STRIDE + 5]

  fun sectionFirstBlock(s: Int) = sectionTable[s * 2]
  fun sectionBlockCount(s: Int) = sectionTable[s * 2 + 1]

  fun rowOfBlock(block: Int): Int = rowByBlock.getOrElse(block) { -1 }

  fun hasSameBlockMetadata(i: Int, other: ReaderRows): Boolean {
    val start = i * BLOCK_STRIDE
    return (start until start + BLOCK_STRIDE).all { blockTable[it] == other.blockTable[it] }
  }

  companion object {
    // Type, level, section, frame, width, height and flags.
    private const val BLOCK_STRIDE = 7
    val EMPTY = ReaderRows(0L, IntArray(0), IntArray(0), emptyList(), IntArray(0))

    fun rebuildRows(
      handle: Long,
      loadRows: (Long) -> ReaderRows,
      dispatchError: (String, String) -> Unit,
    ): ReaderRows {
      if (handle == 0L) return EMPTY
      return try {
        loadRows(handle)
      } catch (_: InvalidRowPlan) {
        dispatchError("READER_INVALID_ARGUMENT", "Invalid reader row plan")
        EMPTY
      }
    }

    private class InvalidRowPlan : IllegalArgumentException()

    fun build(
      snapshot: Long,
      blockTable: IntArray,
      sectionTable: IntArray,
      plan: IntArray,
      blockId: (Int) -> String?,
      sectionId: (Int) -> String?,
      appendInserts: (String, String, MutableList<Row>) -> Unit,
    ): ReaderRows {
      if (plan.size % 4 != 0 || blockTable.size % BLOCK_STRIDE != 0 || sectionTable.size % 2 != 0) {
        throw InvalidRowPlan()
      }
      val rows = ArrayList<Row>(plan.size / 4)
      val rowByBlock = IntArray(blockTable.size / BLOCK_STRIDE) { -1 }
      var nextBlock = 0
      for (k in plan.indices step 4) {
        val block = plan[k]
        val first = plan[k + 1]
        val last = plan[k + 2]
        if (first != nextBlock || last >= rowByBlock.size || block !in first..last || plan[k + 3] !in 0..1) {
          throw InvalidRowPlan()
        }
        nextBlock = last + 1
        val section = blockTable[last * BLOCK_STRIDE + 2]
        if (section !in 0 until sectionTable.size / 2) throw InvalidRowPlan()
        val id = blockId(block) ?: throw InvalidRowPlan()
        for (i in first..last) appendInserts("beforeBlock", blockId(i) ?: throw InvalidRowPlan(), rows)
        val pos = rows.size
        rows += Row.Block(id, block, first, last, plan[k + 3] == 1)
        for (i in first..last) {
          rowByBlock[i] = pos
          appendInserts("afterBlock", blockId(i) ?: throw InvalidRowPlan(), rows)
        }
        if (last == sectionTable[section * 2] + sectionTable[section * 2 + 1] - 1) {
          appendInserts("sectionEnd", sectionId(section) ?: throw InvalidRowPlan(), rows)
        }
      }
      if (nextBlock != rowByBlock.size) throw InvalidRowPlan()
      for (s in 0 until sectionTable.size / 2) {
        if (sectionTable[s * 2 + 1] == 0) {
          appendInserts("sectionEnd", sectionId(s) ?: throw InvalidRowPlan(), rows)
        }
      }
      return ReaderRows(snapshot, blockTable, sectionTable, rows, rowByBlock)
    }
  }
}
