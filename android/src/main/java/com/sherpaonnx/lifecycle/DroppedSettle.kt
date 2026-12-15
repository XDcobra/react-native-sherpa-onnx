package com.sherpaonnx.lifecycle

/**
 * What a queued run that never starts does: [onDropped] frees what the run holds and says whether
 * the promise was already settled by someone else (a cancel or a quiesce that rejected the queued
 * run at once); [reject] settles it only when it was not, so a promise is never settled twice.
 * [reject] runs even when [onDropped] throws.
 */
internal inline fun settleDropped(onDropped: () -> Boolean, reject: () -> Unit) {
  var alreadySettled = false
  try {
    alreadySettled = onDropped()
  } finally {
    if (!alreadySettled) reject()
  }
}
