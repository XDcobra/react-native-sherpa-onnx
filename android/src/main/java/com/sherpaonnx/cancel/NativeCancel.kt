package com.sherpaonnx.cancel

/**
 * The Kotlin face of the one native cancel registry (common/SoCancel.h). An operation takes a
 * [Lease] on the calling thread before it queues its work, runs the native code against the
 * lease's flag ([Lease.address]), and closes it in a finally block. Every `cancelX(operationId)`
 * of the modules ends in [cancel]; no poll thread mirrors a Kotlin flag into native memory.
 */
object NativeCancel {
  /** A decode / ingest / video operation: a JS reload cancels the whole group. */
  const val GROUP_DECODE = 1

  init {
    try {
      System.loadLibrary("sherpaonnx")
    } catch (e: UnsatisfiedLinkError) {
      throw RuntimeException("Failed to load sherpaonnx library: ${e.message}")
    }
  }

  /**
   * Registers [operationId]. [honourEarlyCancel] applies a cancel that arrived first (the call
   * registers on a worker thread); an operation registered on the calling thread before it is
   * queued drops such a cancel as stale.
   */
  fun lease(operationId: String, group: Int = 0, honourEarlyCancel: Boolean = false): Lease =
    Lease(nativeAcquire(operationId, honourEarlyCancel, group))

  /** Cancels the operation (or remembers the cancel for the next registration of the id). */
  fun cancel(operationId: String) = nativeCancel(operationId)

  /** Whether the active operation [operationId] was cancelled (false for an id that is not registered). */
  fun isCancelled(operationId: String): Boolean = operationId.isNotEmpty() && nativeIsOperationCancelled(operationId)

  /** Cancels every active operation of [group]. */
  fun cancelGroup(group: Int) = nativeCancelGroup(group)

  class Lease internal constructor(handle: Long) : AutoCloseable {
    private val handle = java.util.concurrent.atomic.AtomicLong(handle)

    /** The native `std::atomic<bool>` the long native loops read, as a pointer for JNI. */
    val address: Long = nativeFlagAddress(handle)

    /** False once the lease is closed. */
    val isCancelled: Boolean
      get() {
        val h = handle.get()
        return h != 0L && nativeIsCancelled(h)
      }

    /** Ends the registration; closing a lease again does nothing. */
    override fun close() {
      val h = handle.getAndSet(0L)
      if (h != 0L) nativeRelease(h)
    }
  }

  @JvmStatic external fun nativeAcquire(operationId: String, honourEarlyCancel: Boolean, group: Int): Long
  @JvmStatic external fun nativeRelease(handle: Long)
  @JvmStatic external fun nativeFlagAddress(handle: Long): Long
  @JvmStatic external fun nativeIsCancelled(handle: Long): Boolean
  @JvmStatic external fun nativeIsOperationCancelled(operationId: String): Boolean
  @JvmStatic external fun nativeCancel(operationId: String)
  @JvmStatic external fun nativeCancelGroup(group: Int)
}
