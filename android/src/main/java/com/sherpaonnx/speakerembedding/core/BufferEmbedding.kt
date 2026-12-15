package com.sherpaonnx.speakerembedding.core

import com.sherpaonnx.bridge.computePayload

/** JS sees [] for an empty range. Internal identify/enroll callers skip it and still need the rate. */
internal class BufferEmbedding(raw: HashMap<String, Any>) {
  val sampleRate = (raw.remove("sampleRate") as? Number)?.toInt() ?: 0
  val payload = computePayload(raw)
  val embedding = checkNotNull(payload["embedding"] as? FloatArray) {
    "Speaker embedding compute missing embedding"
  }.takeIf { it.isNotEmpty() }
}

/** The manager consumes the same flat, input-ordered rows enrollment returns to JS. */
internal fun flattenEnrollment(rows: List<FloatArray>): FloatArray {
  if (rows.isEmpty()) return FloatArray(0)
  if (rows.size == 1) return rows.first()
  val dim = rows.first().size
  val flat = FloatArray(Math.multiplyExact(dim, rows.size))
  var offset = 0
  for (row in rows) {
    check(row.size == dim) { "Speaker embedding dimension mismatch during enroll" }
    System.arraycopy(row, 0, flat, offset, dim)
    offset += dim
  }
  return flat
}
