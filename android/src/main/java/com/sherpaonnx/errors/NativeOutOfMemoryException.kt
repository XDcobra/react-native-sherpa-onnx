package com.sherpaonnx.errors

/**
 * A native call failed with a C++ `std::bad_alloc` or a Java allocation failed while JNI
 * converted the result. The typed exception lets each module map the failure to
 * its own `<MODULE>_OUT_OF_MEMORY` code. The class name is referenced from native code.
 */
class NativeOutOfMemoryException(message: String) : RuntimeException(message)
