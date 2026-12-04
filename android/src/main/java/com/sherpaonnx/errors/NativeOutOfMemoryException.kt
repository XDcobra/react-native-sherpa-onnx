package com.sherpaonnx.errors

/**
 * A native call failed with a C++ `std::bad_alloc`. Thrown by the JNI guard
 * (`JniGuardNativeRun`) in place of a plain `RuntimeException`, so a module can map it to
 * its own `<MODULE>_OUT_OF_MEMORY` code. The class name is referenced from native code.
 */
class NativeOutOfMemoryException(message: String) : RuntimeException(message)
